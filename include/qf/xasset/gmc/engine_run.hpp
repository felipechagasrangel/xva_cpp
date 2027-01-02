#pragma once
// Construtor, run() e fechamento: lotes, threads e os perfis finais.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qf/threads.hpp"
#include "qf/xasset/gmc/capital.hpp"
#include "qf/xasset/gmc/engine_tape.hpp"
#include "qf/xasset/gmc/initial_margin.hpp"

namespace qf::xa::gmc {

inline GenericEngine::GenericEngine(GenericMarket mkt, std::vector<GenericNettingSet> sets, FundingCurves fund, GenericConfig cfg)
    : mkt_(std::move(mkt)), book_(std::move(sets)), fund_(std::move(fund)), cfg_(std::move(cfg)) {
    const auto t0 = std::chrono::steady_clock::now();
    if (const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_; !pm.smiles.empty())
        for (auto& s : book_)
            for (auto& t : s.trades)
                for (auto& f : t.flows) f.vol_scale = smile_scale(pm, f);
    make_worlds();
    validate_market();
    validate_credit();
    compile_dates_and_groups();
    compile_factors();
    compile_trades();
    compile_calls();
    compile_exercise();
    compile_weights();
    margin_curve_.assign(mkt_.curves.size(), false), margin_scalar_.assign(mkt_.scalars.size(), false);
    for (const auto& s : book_) {
        validate_margin(s, mkt_);
        if (!s.margin) continue;
        for (std::size_t c : detail::margin_curves(*s.margin, mkt_)) margin_curve_[c] = true;
        if (!s.margin->pair.empty()) margin_scalar_[mkt_.scalar(s.margin->pair)] = true;
    }
    compile_seconds_ = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

inline XvaCurves GenericEngine::xva_curves() const {
    XvaCurves c;
    for (const auto& s : book_) c.hazard.push_back(s.hazard), c.lgd.push_back(s.lgd);
    c.own = cfg_.own;
    c.fund = fund_;
    c.col_rec = cfg_.col_spread_rec;
    c.col_post = cfg_.col_spread_post;
    c.survival_weighting = cfg_.survival_weighting;
    c.scope = cfg_.funding;
    return c;
}

inline std::vector<std::vector<double>> GenericEngine::exercise_boundaries() const {
    std::vector<std::vector<double>> out;
    for (std::size_t b = 0; b < barriers_.size(); ++b) {
        if (!barriers_[b].american) continue;
        out.emplace_back();
        for (std::size_t i = 0; i <= barriers_[b].end; ++i) {
            const double e = edge_[b * nodes_.size() + i];
            out.back().push_back(e > 500.0 ? 1e300 : e < -500.0 ? 0.0 : std::exp(e));
        }
    }
    return out;
}

inline std::vector<std::string> GenericEngine::groups_with_rounding() const {
    std::vector<std::string> out;
    for (const auto& g : groups_)
        if (g.csa.rounding > 0.0) out.push_back(g.name);
    return out;
}

inline auto GenericEngine::collateral_groups() const -> std::vector<GroupInfo> {
    std::vector<GroupInfo> out;
    for (const auto& g : groups_) out.push_back({g.name, g.ns, g.csa});
    return out;
}

inline std::size_t GenericEngine::n_risk_factors() const {
    std::size_t n = 0;
    for (std::size_t c = 0; c < mkt_.curves.size(); ++c) n += curve_on_[c] ? Mact_ : 0;
    for (bool b : scalar_on_) n += b;
    return n;
}

inline State GenericEngine::state() const {
    State s;
    for (const auto& c : mkt_.curves) s.curve.push_back(c.derived() ? c.spread : c.f0);
    for (const auto& x : mkt_.scalars) s.scalar.push_back(x.S0);
    return s;
}

inline VolState GenericEngine::vols_of(const GenericMarket& m) {
    VolState v;
    for (const auto& c : m.curves) v.curve.push_back(c.vol);
    for (const auto& x : m.scalars) {
        v.scalar.push_back(x.vol);
        auto& g = v.sigma.emplace_back();
        for (std::size_t b = 0; b < x.vol_steps(); ++b) g.push_back(x.sigma(b));
    }
    return v;
}

inline VolState GenericEngine::zero_vols() const {
    VolState v = vols();
    for (auto& c : v.curve)
        for (auto& row : c) std::fill(row.begin(), row.end(), 0.0);
    std::fill(v.scalar.begin(), v.scalar.end(), 0.0);
    for (auto& g : v.sigma) std::fill(g.begin(), g.end(), 0.0);
    return v;
}

inline GenericEngine GenericEngine::with_vols(const VolState& dir, double eps) const {
    GenericMarket m = mkt_;
    for (std::size_t c = 0; c < m.curves.size(); ++c)
        for (std::size_t k = 0; k < m.curves[c].vol.size(); ++k)
            for (std::size_t d = 0; d < m.curves[c].vol[k].size(); ++d) m.curves[c].vol[k][d] += eps * dir.curve[c][k][d];
    for (std::size_t x = 0; x < m.scalars.size(); ++x) {
        auto& sc = m.scalars[x];
        sc.vol += eps * dir.scalar[x];
        if (dir.sigma.empty() || std::all_of(dir.sigma[x].begin(), dir.sigma[x].end(), [](double v) { return v == 0.0; })) continue;
        std::vector<double> g;
        for (std::size_t b = 0; b < sc.vol_steps(); ++b) g.push_back(sc.sigma(b) + eps * dir.sigma[x][b]);
        set_vol_term(sc, sc.vol_shape.edges, g);
    }
    return GenericEngine(std::move(m), book_, fund_, cfg_);
}

inline State GenericEngine::zero_state() const {
    State s = state();
    for (auto& c : s.curve) std::fill(c.begin(), c.end(), 0.0);
    std::fill(s.scalar.begin(), s.scalar.end(), 0.0);
    return s;
}

inline void GenericEngine::observe_scenario(std::size_t s, const std::function<void(const MarketView&)>& obs) const {
    Work<double> w(*this);
    draw(w, s);
    start(w, state());
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        if (i) advance(w, i - 1);
        obs(MarketView{this, i, w.lnB[i], &w.f, &w.S});
    }
}

inline PathDump GenericEngine::dump_path(std::size_t scenario) const {
    if (scenario >= cfg_.n_paths) throw std::out_of_range("dump_path: cenario inexistente");
    Work<double> w(*this);
    PathDump d;
    draw(w, scenario);
    start(w, state());
    forward(w, scenario, nullptr, nullptr, &d);
    return d;
}

inline GenericResult GenericEngine::run(SensMode mode, const State* st) const {
    const auto t0 = std::chrono::steady_clock::now();
    if (mode != SensMode::None && (mkt_.pricing || std::any_of(mkt_.scalars.begin(), mkt_.scalars.end(), [](const auto& x) { return x.zero_drift; })))
        throw std::invalid_argument("GenericEngine: vol de apreco separada e drift zero sao so para PFE, sem sensibilidades");
    const State s0 = st ? *st : state();
    for (double x : s0.scalar)
        if (!(x > 0.0)) throw std::invalid_argument("GenericEngine: spot inicial precisa ser > 0");
    const std::size_t draws = cfg_.antithetic ? cfg_.n_paths / 2 : cfg_.n_paths;
    const std::size_t n_blocks = (draws + cfg_.batch - 1) / cfg_.batch;
    unsigned nt = cfg_.n_threads ? cfg_.n_threads : default_threads();
    nt = static_cast<unsigned>(std::min<std::size_t>(nt, n_blocks));

    GenericResult r;
    r.threads = nt;
    r.traces.resize(cfg_.trace.size());
    if (cfg_.path_values) r.paths.resize(cfg_.n_paths);
    std::vector<std::vector<Vec>> by_set;
    if (cfg_.path_values_by_set && mode == SensMode::FullTape) throw std::invalid_argument("GenericEngine: path_values_by_set nao vale em FullTape");
    if (cfg_.gradients_by_set && (mode == SensMode::FullTape || cfg_.funding != FundingScope::NettingSet)) throw std::invalid_argument("GenericEngine: gradients_by_set pede FundingScope::NettingSet, e nao vale em FullTape");
    if (cfg_.path_values_by_set) by_set.assign(book_.size(), std::vector<Vec>(cfg_.n_paths));
    if (cfg_.pfe && mode != SensMode::FullTape) pfe_alloc(r);
    std::vector<float> pfe(cfg_.pfe && mode != SensMode::FullTape ? cfg_.n_paths * sets_.size() * pfe_node_.size() : 0);

    // Cada lote tem o seu acumulador, e os lotes são somados EM ORDEM: o resultado é
    // bit a bit o mesmo com qualquer número de threads.
    const std::vector<double> edges = st && !edge_.empty() ? exercise_edges(s0) : edge_;
    Acc total(*this, mode);
    std::map<std::size_t, std::unique_ptr<Acc>> pending;
    std::size_t next_merge = 0;
    std::mutex mu;
    std::atomic<std::size_t> next{0};
    std::vector<std::exception_ptr> errors(nt);
    std::vector<aad::TapeStats> tapes(nt);

    auto worker = [&](unsigned id) {
        try {
            std::unique_ptr<TapeRunner> tape;
            std::unique_ptr<Work<double>> w;
            if (mode == SensMode::FullTape)
                tape = std::make_unique<TapeRunner>(*this, s0);
            else
                w = std::make_unique<Work<double>>(*this), w->edge = edges;
            std::unique_ptr<PathAdjoint> pa;
            if (mode == SensMode::Hybrid) pa = std::make_unique<PathAdjoint>(*this);
            for (std::size_t b; (b = next++) < n_blocks;) {
                auto acc = std::make_unique<Acc>(*this, mode);
                const std::size_t e = std::min(draws, (b + 1) * cfg_.batch);
                for (std::size_t p = b * cfg_.batch; p < e; ++p) {
                    Vec m{};
                    const std::size_t legs = cfg_.antithetic ? 2 : 1;
                    for (std::size_t q = 0; q < legs; ++q) {
                        const std::size_t s = p * legs + q;
                        Vec v;
                        if (tape) {
                            v = tape->path(s, *acc);
                        } else {
                            if (q == 0)
                                draw(*w, s);
                            else
                                for (double& x : w->z) x = -x;  // o par -Z reusa o mesmo sorteio
                            start(*w, s0);
                            PathDump* dump = nullptr;
                            for (std::size_t k = 0; k < cfg_.trace.size(); ++k)
                                if (cfg_.trace[k] == s) dump = &r.traces[k];
                            v = forward(*w, s, acc.get(), pa.get(), dump, pfe.empty() ? nullptr : pfe.data());
                            if (pa) {
                                pa->sweep_collateral(*this);
                                if (cfg_.vega) {
                                    scatter_path_back(*w, *pa, *acc);
                                } else {
                                    start(*w, s0);
                                    scatter_path(*w, *pa, *acc);
                                }

                            }
                        }
                        if (cfg_.path_values) r.paths[s] = v;
                        for (std::size_t n = 0; n < by_set.size(); ++n) by_set[n][s] = w->by_set[n];
                        for (std::size_t j = 0; j < kMeasures; ++j) m[j] += v[j] / static_cast<double>(legs);
                    }
                    for (std::size_t j = 0; j < kMeasures; ++j) {
                        acc->m1[j] += m[j];
                        acc->m2[j] += m[j] * m[j];
                    }
                }
                std::lock_guard<std::mutex> lock(mu);
                pending[b] = std::move(acc);
                for (auto it = pending.find(next_merge); it != pending.end(); it = pending.find(next_merge)) {
                    total.add(*it->second);
                    pending.erase(it);
                    ++next_merge;
                }
            }
            if (tape) tapes[id] = tape->tape.stats();
        } catch (...) {
            errors[id] = std::current_exception();
            next = n_blocks;
        }
    };
    std::vector<std::thread> pool;
    for (unsigned i = 0; i < nt; ++i) pool.emplace_back(worker, i);
    for (auto& th : pool) th.join();
    for (auto& e : errors)
        if (e) std::rethrow_exception(e);

    finish(r, total, mode, s0, draws, pfe);
    for (std::size_t n = 0; n < by_set.size(); ++n) r.sets[n].paths = std::move(by_set[n]);
    for (const auto& ts : tapes) {
        r.tape_peak_nodes = std::max(r.tape_peak_nodes, ts.peak_nodes);
        r.tape_bytes += ts.capacity_bytes;
    }
    r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return r;
}

inline void GenericEngine::pfe_alloc(GenericResult& r) const {
    for (std::uint32_t n : pfe_node_) r.t_pfe.push_back(node_time(n));
}

// G_c(nó) -> f0: dG(m)/df0[b] = tempo do balde b antes de t_m.  Derivada -> base + spread.
inline State GenericEngine::from_nodes(const std::vector<Vec>& G, const std::vector<Vec>& X, std::size_t m, const State& s0,
                 double scale) const {
    State g = zero_state();
    const std::size_t N = nodes_.size();
    for (std::size_t c = 0; c < mkt_.curves.size(); ++c) {
        if (!curve_on_[c]) continue;
        std::vector<double> d(Mact_, 0.0);
        double full = 0.0;  // soma dos nós que já cobrem o balde inteiro
        std::size_t n = N;
        for (std::size_t b = Mact_; b-- > 0;) {
            const int lo = static_cast<int>(b) * kDaysPerBucket, hi = lo + kDaysPerBucket;
            double part = 0.0;
            for (; n > 0 && nodes_[n - 1] > lo; --n) {
                if (nodes_[n - 1] >= hi)
                    full += G[c * N + n - 1][m];
                else
                    part += G[c * N + n - 1][m] * (nodes_[n - 1] - lo);
            }
            d[b] = (full * kDaysPerBucket + part) / kDaysPerYear * scale;
            for (std::size_t j = n; j < N && nodes_[j] < hi; ++j) full += G[c * N + j][m];
        }
        for (std::size_t b = 0; b < Mact_; ++b) {
            g.curve[c][b] += d[b];
            if (mkt_.curves[c].derived()) g.curve[mkt_.base_of(c)][b] += d[b];
        }
    }
    for (std::size_t x = 0; x < X.size(); ++x)
        if (scalar_on_[x]) g.scalar[x] = X[x][m] / s0.scalar[x] * scale;
    return g;
}

inline State GenericEngine::from_tape(const std::vector<Vec>& adj, std::size_t m, const State& s0, double scale, VolState* vega) const {
    aad::Tape tape;
    aad::TapeScope scope(tape);
    TapeInputs in(*this, s0);
    tape.set_mark();
    for (std::size_t i = 0; i < adj.size(); ++i) tape.adjoint(static_cast<aad::Index>(i)) = adj[i][m];
    tape.propagate_mark_to_start();
    State g = zero_state();
    for (std::size_t c = 0; c < in.curve.size(); ++c)
        for (std::size_t j = 0; j < in.curve[c].size(); ++j) g.curve[c][j] = in.curve[c][j].adjoint() * scale;
    for (std::size_t x = 0; x < in.S0.size(); ++x)
        if (scalar_on_[x]) g.scalar[x] = in.S0[x].adjoint() * scale;
    if (cfg_.vega) {
        *vega = zero_vols();
        for (std::size_t c = 0; c < vega->curve.size(); ++c)
            for (std::size_t k = 0; curve_on_[c] && k < vega->curve[c].size(); ++k)
                for (std::size_t d = 1; d < Mact_; ++d) vega->curve[c][k][d] = in.vol.vol.curve[c][k][d].adjoint() * scale;
        for (std::size_t x = 0; x < vega->scalar.size(); ++x) {
            vega->scalar[x] = in.vol.vol.scalar[x].adjoint() * scale;
            for (std::size_t b = 0; b < vega->sigma[x].size(); ++b) vega->sigma[x][b] = in.vol.vol.sigma[x][b].adjoint() * scale;
        }
    }
    return g;
}

// Dos adjuntos acumulados às derivadas do mercado, por medida
inline void GenericEngine::gradients(const Grad& a, const State& s0, std::array<State*, 4> grads, std::array<VolState*, 4> vegas) const {
    const double n = static_cast<double>(cfg_.n_paths);
    auto G = a.G, sig = a.sig;
    if (!edge_.empty()) exercise_adjoint(s0, a.edge, G, cfg_.vega ? &sig : nullptr);
    if (cfg_.vega) {
        auto bvol = a.vol, bsig = std::move(sig);
        for (std::size_t c = 0; c < mkt_.curves.size(); ++c)
            if (curve_on_[c] && !mkt_.curves[c].derived()) drift_adjoint(c, &a.mu[mu_begin_[c]], bvol, bsig);
        for (const auto& l : logs_) convexity_adjoint(l, &a.conv[l.begin], bvol, bsig);
        for (const auto& q : caplets_) rate_variance_adjoint(q, &a.conv[q.begin], bvol);
        for (const auto& q : covs_) rate_cov_adjoint(q, &a.conv[q.begin], bvol, bsig);
        for (const auto& q : forwards_) forward_variance_adjoint(q, &a.conv[q.begin], bvol, bsig);
        for (std::size_t m = 0; m < kMeasures; ++m) {
            VolState& v = *vegas[m] = zero_vols();
            for (std::size_t c = 0; c < v.curve.size(); ++c)
                for (std::size_t k = 0; curve_on_[c] && k < v.curve[c].size(); ++k)
                    for (std::size_t d = 1; d < Mact_; ++d) v.curve[c][k][d] = bvol[vol_begin_[c] + k * Mact_ + d][m] / n;
            for (std::size_t s = 0; s < v.scalar.size(); ++s)
                for (std::size_t b = 0; b < v.sigma[s].size(); ++b) {
                    const auto& q = mkt_.scalars[s].vol_shape.values;
                    v.sigma[s][b] = bsig[sig_begin_[s] + b][m] / n;
                    v.scalar[s] += v.sigma[s][b] * (q.empty() ? 1.0 : q[b]);
                }
        }
    }
    for (std::size_t m = 0; m < kMeasures; ++m) *grads[m] = from_nodes(G, a.X, m, s0, 1.0 / n);
}

inline void GenericEngine::finish(GenericResult& r, const Acc& a, SensMode mode, const State& s0, std::size_t draws,
            std::vector<float>& pfe) const {
    const std::size_t E = expo_.size(), N = sets_.size();
    const double n = static_cast<double>(cfg_.n_paths), nd = static_cast<double>(draws);
    r.t = t_;
    const std::size_t S = book_.size();
    // Média entre os mundos. epe: a que o default do cliente encontra; as outras: com o cliente vivo.
    auto mix = [&](const std::vector<double>& v, std::size_t s, std::size_t e, bool cva) {
        double x = v[e * N + s] * (cva ? worlds_[s].cva : worlds_[s].other)[e];
        for (std::size_t k = S; k < N; ++k)
            if (worlds_[k].book == s) x += v[e * N + k] * (cva ? worlds_[k].cva : worlds_[k].other)[e];
        return x / n;
    };
    for (std::size_t s = 0; s < S; ++s) {
        NettingSetResult o;
        o.id = book_[s].id;
        for (std::size_t e = 0; e < E; ++e) {
            o.epe.push_back(mix(a.epe, s, e, true));
            o.ene.push_back(mix(a.ene, s, e, false));
            o.col_rec.push_back(mix(a.rec, s, e, false));
            o.col_post.push_back(mix(a.post, s, e, false));
        }
        const auto q = quantile_index(cfg_.n_paths, cfg_.pfe_quantile);
        for (std::size_t m = 0; !pfe.empty() && m < pfe_node_.size(); ++m) {
            float* b = &pfe[(s * pfe_node_.size() + m) * cfg_.n_paths];
            if (cfg_.path_exposures && nodes_[pfe_node_[m]] % kDaysPerBucket == 0) o.exposure.insert(o.exposure.end(), b, b + cfg_.n_paths);
            std::nth_element(b, b + q, b + cfg_.n_paths);
            o.pfe.push_back(b[q]);
        }
        if (book_[s].margin) margin_profile(*book_[s].margin, mkt_, s0, t_, o, &book_[s]);
        r.sets.push_back(std::move(o));
    }
    const bool port = cfg_.funding == FundingScope::Portfolio;
    for (std::size_t u = 0; u < (port ? 1 : S); ++u) {
        FundingResult o;
        o.id = port ? "portfolio" : book_[u].id;
        for (std::size_t e = 0; e < E; ++e) {
            o.epe.push_back(port ? a.epeF[e] / n : mix(a.epeF, u, e, false));
            o.ene.push_back(port ? a.eneF[e] / n : mix(a.eneF, u, e, false));
        }
        r.funding.push_back(std::move(o));
    }
    const XvaIntegral x = integrate(r, xva_curves());
    for (std::size_t s = 0; s < S; ++s)
        r.sets[s].cva = x.sets[s].cva, r.sets[s].dva = x.sets[s].dva, r.sets[s].colva = x.sets[s].colva, r.sets[s].mva = x.sets[s].mva;
    for (std::size_t u = 0; u < r.funding.size(); ++u) {
        auto& f = r.funding[u];
        f.fca = x.funding[u].fca, f.fba = x.funding[u].fba, f.fva = x.funding[u].fva();
    }
    r.cva = x.total.cva, r.dva = x.total.dva, r.colva = x.total.colva, r.mva = x.total.mva;
    r.fca = x.total.fca, r.fba = x.total.fba, r.fva = x.total.fva();
    r.kva = kva(r, book_, mkt_, s0, xva_curves(), cfg_.capital);
    auto se = [&](double s1, double s2) {
        return nd > 1 ? std::sqrt(std::max(s2 / nd - (s1 / nd) * (s1 / nd), 0.0) / (nd - 1.0)) : 0.0;
    };
    double* ses[] = {&r.cva_se, &r.dva_se, &r.fva_se, &r.colva_se};
    State* grads[] = {&r.dcva, &r.ddva, &r.dfva, &r.dcolva};
    VolState* vegas[] = {&r.vcva, &r.vdva, &r.vfva, &r.vcolva};
    if (mode == SensMode::Hybrid) {
        Grad all = a.grad[0];
        for (std::size_t k = 1; k < a.grad.size(); ++k) all.add(a.grad[k]);
        gradients(all, s0, std::to_array(grads), std::to_array(vegas));
    }
    const XvaCurves curves = xva_curves();
    for (std::size_t k = 0; mode == SensMode::Hybrid && cfg_.gradients_by_set && k < S; ++k) {
        SetGradients& o = r.by_set.emplace_back();
        gradients(a.grad[k], s0, {&o.dcva, &o.ddva, &o.dfva, &o.dcolva}, {&o.vcva, &o.vdva, &o.vfva, &o.vcolva});
        GenericResult one;
        one.t = r.t, one.sets = {r.sets[k]};
        margin_gradient(one, {book_[k]}, mkt_, s0, xva_weights(r.t, curves.only(k)), o.dmva = zero_state());
    }
    if (mode != SensMode::None) r.dmva = zero_state(), margin_gradient(r, book_, mkt_, s0, xva_weights(r.t, xva_curves()), r.dmva);
    for (std::size_t m = 0; m < kMeasures; ++m) {
        *ses[m] = se(a.m1[m], a.m2[m]);
        if (mode == SensMode::FullTape) *grads[m] = from_tape(a.tape, m, s0, 1.0 / n, vegas[m]);
    }
}

}  // namespace qf::xa::gmc
