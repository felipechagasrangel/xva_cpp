#pragma once
// Passada 1: simula, precifica, chama margem e acumula exposição.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <type_traits>
#include <vector>

#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

template <class T>
T GenericEngine::required(const Csa& c, const T& v) {
    return aad::positive_part(T(v - c.threshold_cpty)) - aad::positive_part(T(-v - c.threshold_own)) +
           c.independent_amount;
}

inline double GenericEngine::required_slope(const Csa& c, double v) {
    return (v > c.threshold_cpty ? 1.0 : 0.0) + (-v > c.threshold_own ? 1.0 : 0.0);
}

// Parte do saldo que abate o funding, e a sua derivada
inline double GenericEngine::fund_slope(const Group& g, double held) const {
    return from_csa() && (g.csa.rehypothecation || held < 0.0) ? 1.0 : 0.0;
}

// Peso do mundo n em t_i. grad[p]: derivada em ln da sobrevivência de cada referência simulada
template <class T>
T GenericEngine::path_weight(const Work<T>& w, std::size_t n, std::size_t e, std::size_t i, std::array<double, 3>* grad) const {
    const auto& paths = worlds_[n].paths;
    T q(1.0);
    std::array<double, 3> f{1.0, 1.0, 1.0}, d{};
    for (std::size_t p = 0; p < paths.size(); ++p) {
        const T s = aad::exp(paths[p].common[e] - w.lnBp[paths[p].proj * nodes_.size() + i]);
        q = q * (paths[p].gone ? T(1.0 - s) : s);
        f[p] = paths[p].gone ? 1.0 - value_of(s) : value_of(s), d[p] = paths[p].gone ? -value_of(s) : value_of(s);
    }
    if (grad)
        for (std::size_t p = 0; p < paths.size(); ++p) {
            (*grad)[p] = d[p];
            for (std::size_t o = 0; o < paths.size(); ++o)
                if (o != p) (*grad)[p] *= f[o];
        }
    return q;
}

template <class T>
auto GenericEngine::forward_t(Work<T>& w, std::size_t scenario, Acc* acc, PathAdjoint* pa, PathDump* dump,
                                   float* pfe) const -> std::array<T, kMeasures> {
    const std::size_t N = sets_.size(), G = groups_.size(), K = trades_.size(), U = n_fund_;
    std::array<T, kMeasures> xva{};
    std::vector<T> fund(U);
    if (cfg_.path_values_by_set) w.by_set.assign(book_.size(), {});
    // Soma na medida m e, se pedido, na conta do netting set (o mundo n pertence a um)
    auto give = [&](std::size_t n, std::size_t m, const T& x) {
        xva[m] += x;
        if (cfg_.path_values_by_set) w.by_set[worlds_[n].book][m] += value_of(x);
    };
    // o termo de fronteira só existe no gradiente: sem ele, nada a guardar
    const bool boundary = boundary_on() && (pa || std::is_same_v<T, aad::Number>);
    if (boundary) {
        w.margin.assign(expo_.size() * G, {});
        w.net.assign(expo_.size() * N, 0.0);
        w.fnet.assign(expo_.size() * U, 0.0);
        w.disc.assign(expo_.size(), 0.0);
    }
    w.weight.assign(N, T(1.0));
    if (boundary) w.path.assign(expo_.size() * N, 1.0);
    if (dump) {
        dump->scenario = scenario;
        dump->z = w.z;
        dump->mtm.assign(expo_.size() * N, 0.0);
        dump->exposure.assign(expo_.size() * N, 0.0);
        dump->margin.assign(expo_.size() * G, {});
        dump->t.assign(t_.begin(), t_.begin() + static_cast<std::ptrdiff_t>(expo_.size()));
        for (std::size_t i = 0; i < nodes_.size(); ++i) dump->t_node.push_back(node_time(i));
    }
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        if (i) advance(w, i - 1);
        if (i + 1 == nodes_.size()) break;  // no último nó todos os trades já venceram
        discount_factors(w, i);
        for (std::uint32_t j : fixing_at_[i]) w.lnR[j] = log_growth(w, j, i);
        T* row = &w.ring[(i % ring_) * K];
        for (std::size_t k = 0; k < K; ++k) {
            row[k] = needed(k, i) ? price(w, k, i) : T(0.0);
            if (trades_[k].alive != kNone) row[k] = row[k] * alive_[trades_[k].alive + i];
        }
        if (i == 0)
            for (std::size_t g = 0; g < G; ++g) {
                T v(0.0);
                for (std::uint32_t k : groups_[g].trades) v += row[k];
                w.held[g] = groups_[g].balance ? T(*groups_[g].balance) : required(groups_[g].csa, v);
                if (pa) pa->slope0[g] = groups_[g].balance ? 0.0 : required_slope(groups_[g].csa, value_of(v));
            }
        if (i == 0 && boundary) w.init = w.held;
        const std::uint32_t e = expo_of_node_[i];
        if (e == kNone) continue;
        const T D = aad::exp(-w.lnB[i]);
        const double dv = value_of(D);
        w.here.assign(n_grads(), Vec{});  // valor desta data em cada medida: d/dlnB = -valor
        // `raw`: o valor do mundo n sem o peso dele. A derivada do peso vai para a hazard acumulada: d ln S = -d G
        auto weigh = [&](std::size_t n, const Vec& raw) {
            if (!pa || !acc || worlds_[n].paths.empty()) return;
            std::array<double, 3> dq{};
            path_weight(w, n, e, i, &dq);
            for (std::size_t p = 0; p < worlds_[n].paths.size(); ++p) {
                const auto& q = worlds_[n].paths[p];
                axpy4(acc->grad[grad_of(n)].G[q.curve * nodes_.size() + i], raw, -dq[p]);
                if (cfg_.vega) axpy4(pa->vega[grad_of(n)].lnBp[q.proj * nodes_.size() + i], raw, -dq[p]);
            }
        };
        std::fill(fund.begin(), fund.end(), T(0.0));
        for (std::size_t g = 0; g < G; ++g) {
            if (dump) record_margin(w, g, e, dump->margin[e * G + g]);
            margin_call(w, g, e, pa, boundary);
            if (dump) dump->margin[e * G + g].after = value_of(w.held[g]);
        }
        std::size_t g = 0;
        for (std::size_t n = 0; n < N; ++n) {
            const std::size_t en = e * N + n;
            Vec& here = w.here[grad_of(n)];
            const bool weighted = !worlds_[n].paths.empty();
            if (weighted) w.weight[n] = path_weight(w, n, e, i);
            const T Dn = weighted ? T(D * w.weight[n]) : D;
            const double dn = weighted ? value_of(Dn) : dv;
            if (boundary && weighted) w.path[en] = value_of(w.weight[n]);
            Vec raw{};
            T V(0.0);
            for (std::uint32_t k = ns_begin_[n]; k < ns_begin_[n + 1]; ++k)
                if (trades_[k].maturity > i) {
                    if (trades_[k].share == 1.0) V += row[k];
                    else V += row[k] * trades_[k].share;
                }
            T E = V, F = V;
            for (; g < G && groups_[g].ns == n; ++g) {
                const T& C = w.held[g];
                const double c = value_of(C), s = c > 0.0 ? wt_.rec[en] : wt_.post[en];
                E -= C;
                if (fund_slope(groups_[g], c) != 0.0) F -= C;
                if (c != 0.0 && s != 0.0) {  // C > 0: custo s_rec C;  C < 0: ganho -s_post |C|
                    give(n, kCol, Dn * C * s);
                    here[kCol] += dn * c * s, raw[kCol] += dv * c * s;
                }
                if (acc) (c > 0.0 ? acc->rec : acc->post)[en] += dn * std::fabs(c);
            }
            fund[fund_set(n)] += F;
            const double ev = value_of(E), pos = std::max(ev, 0.0), neg = std::max(-ev, 0.0);
            if (ev > 0.0) give(n, kCva, Dn * E * wt_.cva[en]);
            if (ev < 0.0 && wt_.dva[en] != 0.0) give(n, kDva, -(Dn * E * wt_.dva[en]));
            here[kCva] += dn * pos * wt_.cva[en], raw[kCva] = dv * pos * wt_.cva[en];
            here[kDva] += dn * neg * wt_.dva[en], raw[kDva] = dv * neg * wt_.dva[en];
            if (weighted) weigh(n, raw);
            if (boundary) w.net[en] = ev;
            if (pa) {
                Vec& a = pa->wV[en];
                a[kCva] = ev > 0.0 ? dn * wt_.cva[en] : 0.0;
                a[kDva] = ev < 0.0 ? -dn * wt_.dva[en] : 0.0;
            }
            if (acc) {
                acc->epe[en] += dn * pos;
                acc->ene[en] += dn * neg;
            }
            if (pfe && pfe_row_[i] != kNone)
                pfe[(n * pfe_node_.size() + pfe_row_[i]) * cfg_.n_paths + scenario] =
                    static_cast<float>(pos);
            if (dump) {
                dump->mtm[en] = value_of(V);
                dump->exposure[en] = ev;
            }
        }
        for (std::size_t u = 0; u < U; ++u) {
            const double f = value_of(fund[u]), s = f > 0.0 ? wt_.borrow[e * U + u] : wt_.lend[e * U + u];
            const bool weighted = cfg_.funding == FundingScope::NettingSet && !worlds_[u].paths.empty();
            const double dn = weighted ? dv * value_of(w.weight[u]) : dv;
            give(u, kFva, (weighted ? T(D * w.weight[u]) : D) * fund[u] * s);  // F > 0: custo s_b F;  F < 0: benefício -s_l |F|
            w.here[cfg_.gradients_by_set ? grad_of(u) : 0][kFva] += dn * f * s;
            if (weighted) {
                Vec raw{};
                raw[kFva] = dv * f * s;
                weigh(u, raw);
            }
            if (boundary) w.fnet[e * U + u] = f;
            if (pa) pa->wF[e * U + u] = dn * s;
            if (acc) (f > 0.0 ? acc->epeF : acc->eneF)[e * U + u] += dn * std::fabs(f);
        }
        if (boundary) w.disc[e] = dv;
        if (pa) {
            for (g = 0; g < G; ++g) {  // peso direto do saldo: dE/dC = -1, dF/dC = -fund_slope
                const std::size_t en = e * N + groups_[g].ns;
                const double c = value_of(w.held[g]);
                Vec& a = pa->wC[e * G + g];
                a[kCva] = -pa->wV[en][kCva];
                a[kDva] = -pa->wV[en][kDva];
                a[kFva] = -pa->wF[e * U + fund_set(groups_[g].ns)] * fund_slope(groups_[g], c);
                a[kCol] = dv * value_of(w.weight[groups_[g].ns]) * (c > 0.0 ? wt_.rec[en] : c < 0.0 ? wt_.post[en] : 0.0);
            }
            for (std::size_t k = 0; k < w.here.size(); ++k) {
                if (acc)
                    for (std::size_t m = 0; m < kMeasures; ++m) acc->grad[k].G[num_ * nodes_.size() + i][m] -= w.here[k][m];
                if (cfg_.vega) axpy4(pa->vega[k].lnB[i], w.here[k], -1.0);
            }
        }
    }
    if (boundary) boundary_terms(w, pa, xva);
    if (dump) {
        for (const T& x : w.lnB) dump->log_b.push_back(value_of(x));
        for (std::size_t x = 0; x < mkt_.scalars.size(); ++x)
            for (std::size_t i = 0; scalar_on_[x] && i < nodes_.size(); ++i)
                dump->spots.push_back(value_of(w.S[x * nodes_.size() + i]));
        // quem lê o dump só conhece os netting sets de verdade: ficam os mundos em que todas as referências vivem
        for (auto* v : {&dump->mtm, &dump->exposure}) {
            for (std::size_t e = 0; N > book_.size() && e < expo_.size(); ++e)
                for (std::size_t s = 0; s < book_.size(); ++s) (*v)[e * book_.size() + s] = (*v)[e * N + s];
            v->resize(expo_.size() * book_.size());
        }
        dump->cva = value_of(xva[kCva]);
        dump->dva = value_of(xva[kDva]);
        dump->fva = value_of(xva[kFva]);
        dump->colva = value_of(xva[kCol]);
    }
    return xva;
}

inline auto GenericEngine::forward(Work<double>& w, std::size_t scenario, Acc* acc, PathAdjoint* pa, PathDump* dump,
                                  float* pfe) const -> Vec {
    return forward_t(w, scenario, acc, pa, dump, pfe);
}

// Chamada de margem do grupo g na data de exposição e, com o MtM de t - MPOR dos
// trades ainda vivos em t (sem isso, cada vencimento vira um pico falso).
template <class T>
void GenericEngine::margin_call(Work<T>& w, std::size_t g, std::size_t e, PathAdjoint* pa, bool boundary) const {
    const Group& gr = groups_[g];
    const std::size_t G = groups_.size();
    double slope = 0.0, carry = 1.0;
    const T* row = gr.lag[e] != kNone ? &w.ring[(gr.lag[e] % ring_) * trades_.size()] : nullptr;
    T v(0.0);
    bool alive = false;
    for (std::uint32_t k : gr.trades) {
        if (trades_[k].maturity <= expo_[e]) continue;
        alive = true;
        if (row) v += row[k];
    }
    if (!alive) {  // tudo venceu: o colateral volta
        w.held[g] = T(0.0);
        carry = 0.0;
    } else if (row && (gr.can_call[e] || gr.release[e])) {
        const T req = required(gr.csa, v);
        const double delta = value_of(req) - value_of(w.held[g]);
        const double mta = delta > 0.0 ? gr.csa.mta_cpty : gr.csa.mta_own;
        const double width = cfg_.mta_smooth * mta;
        if (cfg_.mta_method == MtaMethod::Trigger && std::fabs(std::fabs(delta) - mta) < 0.5 * width) {
            // saldo += g(|d|) A,  A = d (ou d arredondado, constante por partes)
            const T d = req - w.held[g];
            const T x = ((delta > 0.0 ? d : T(-d)) - mta) / width + 0.5;
            const T s = x * x * (3.0 - 2.0 * x);
            const double xv = value_of(x), ds = 6.0 * xv * (1.0 - xv) / width * (delta > 0.0 ? 1.0 : -1.0);
            double q = 0.0;  // d(g A)/dd
            if (gr.csa.rounding > 0.0) {
                const double A = std::round(delta / gr.csa.rounding) * gr.csa.rounding;
                w.held[g] = w.held[g] + s * A;
                q = ds * A;
            } else {
                w.held[g] = w.held[g] + s * d;
                q = ds * delta + value_of(s);
            }
            slope = q * required_slope(gr.csa, value_of(v));
            carry = 1.0 - q;
            store_margin(pa, e * G + g, slope, carry);
            return;
        }
        const bool small = (delta > 0.0 && delta < gr.csa.mta_cpty) || (delta < 0.0 && -delta < gr.csa.mta_own);
        if (small) {
            // saldo fica: a derivada segue pelo saldo antigo
        } else if (gr.csa.rounding > 0.0) {  // degrau: derivada pathwise nula em V
            w.held[g] = w.held[g] + std::round(delta / gr.csa.rounding) * gr.csa.rounding;
        } else {
            w.held[g] = req;
            slope = required_slope(gr.csa, value_of(v));
            carry = 0.0;
        }
    }
    store_margin(pa, e * G + g, slope, carry);
    if (boundary) {
        auto& m = w.margin[e * G + g];
        m.v = v;
        m.call_date = alive && row && (gr.can_call[e] || gr.release[e]);
        m.dead = !alive;
        m.after = value_of(w.held[g]);
    }
}

// Só para o dump: classifica a chamada que margin_call vai fazer
template <class T>
void GenericEngine::record_margin(const Work<T>& w, std::size_t g, std::size_t e, MarginCall& m) const {
    const Group& gr = groups_[g];
    m.before = value_of(w.held[g]);
    bool alive = false;
    for (std::uint32_t k : gr.trades) {
        if (trades_[k].maturity <= expo_[e]) continue;
        alive = true;
        if (gr.lag[e] != kNone) m.v_lag += value_of(w.ring[(gr.lag[e] % ring_) * trades_.size() + k]);
    }
    if (!alive) {
        m.status = MarginStatus::Settled;
        return;
    }
    if (gr.lag[e] == kNone) return;
    m.required = gr.csa.required(m.v_lag);
    const double delta = m.required - m.before, mta = delta > 0.0 ? gr.csa.mta_cpty : gr.csa.mta_own;
    m.status = gr.release[e]             ? MarginStatus::Released
               : !gr.can_call[e]         ? MarginStatus::OffSchedule
               : delta == 0.0            ? MarginStatus::Unchanged
               : std::fabs(delta) < mta  ? MarginStatus::BlockedByMta
                                         : MarginStatus::Called;
}

inline void GenericEngine::store_margin(PathAdjoint* pa, std::size_t i, double slope, double carry) {
    if (!pa) return;
    pa->slope[i] = slope;
    pa->carry[i] = carry;
}

template <class T>
auto GenericEngine::replay(const Work<T>& w, std::size_t g, double level) const -> Replay {
    const std::size_t G = groups_.size(), N = sets_.size();
    const Csa& c = groups_[g].csa;
    Replay r;
    double held = value_of(w.init[g]);
    std::size_t source = kNone;
    for (std::size_t e = 0; e < expo_.size(); ++e) {
        const auto& m = w.margin[e * G + g];
        if (m.dead) {
            held = 0.0;
        } else if (m.call_date) {
            const double req = required(c, value_of(m.v)), d = req - held;
            const double mta = d > 0.0 ? c.mta_cpty : c.mta_own;
            const double ratio = mta > 0.0 ? std::fabs(d) / mta : 1e300;
            if (ratio > level) {
                if (ratio < r.level) {
                    r.level = ratio;
                    r.sign_over_mta = (d > 0.0 ? 1.0 : -1.0) / mta;
                    r.e = e;
                    r.source = source;
                }
                if (c.rounding > 0.0) {
                    held += std::round(d / c.rounding) * c.rounding;  // a derivada segue pelo saldo antigo
                } else {
                    held = req;
                    source = e;
                }
            }
        }
        const std::size_t s = e * N + groups_[g].ns, u = e * n_fund_ + fund_set(groups_[g].ns);
        const double E = w.net[s] + m.after - held;
        const double D = w.disc[e] * w.path[s];
        r.xva[kCva] += D * wt_.cva[s] * std::max(E, 0.0);
        r.xva[kDva] += D * wt_.dva[s] * std::max(-E, 0.0);
        r.xva[kCol] += D * held * (held > 0.0 ? wt_.rec[s] : wt_.post[s]);
        if (from_csa()) {
            const double F = w.fnet[u] + m.after * fund_slope(groups_[g], m.after) - held * fund_slope(groups_[g], held);
            r.xva[kFva] += D * F * (F > 0.0 ? wt_.borrow[u] : wt_.lend[u]);
        }
    }
    return r;
}

template <class T>
void GenericEngine::boundary_terms(const Work<T>& w, PathAdjoint* pa, std::array<T, kMeasures>& xva) const {
    const std::size_t G = groups_.size();
    const double width = cfg_.mta_smooth;
    if (pa) {
        std::fill(pa->jump.begin(), pa->jump.end(), Vec{});
        std::fill(pa->jump0.begin(), pa->jump0.end(), Vec{});
    }
    for (std::size_t g = 0; g < G; ++g) {
        const Csa& c = groups_[g].csa;
        if (c.mta_cpty == 0.0 && c.mta_own == 0.0) continue;
        Replay below = replay(w, g, 1.0 - 0.5 * width);
        while (below.level < 1.0 + 0.5 * width) {
            const Replay above = replay(w, g, below.level);
            const double x = (below.level - 1.0) / width + 0.5;
            const double kernel = 6.0 * x * (1.0 - x) / width * below.sign_over_mta;
            Vec q;
            for (std::size_t m = 0; m < kMeasures; ++m) q[m] = kernel * (below.xva[m] - above.xva[m]);
            // dd = d exigido(V_lag da chamada) - d saldo, e o saldo é o exigido na chamada anterior.
            // Na fita: um termo de valor zero e derivada q dd.
            auto add = [&]([[maybe_unused]] const T& v, double slope, Vec* out) {
                for (std::size_t m = 0; m < kMeasures; ++m) {
                    const double k = q[m] * slope;
                    if (k == 0.0) continue;
                    if (out) (*out)[m] += k;
                    if constexpr (std::is_same_v<T, aad::Number>) xva[m] += (v - v.value()) * k;
                }
            };
            auto add_lag = [&](std::size_t e, double sign) {
                const T& v = w.margin[e * G + g].v;
                add(v, sign * required_slope(c, value_of(v)), pa ? &pa->jump[e * G + g] : nullptr);
            };
            add_lag(below.e, 1.0);
            if (below.source != kNone)
                add_lag(below.source, -1.0);
            else
                add(w.init[g], -1.0, pa ? &pa->jump0[g] : nullptr);
            below = above;
        }
    }
}

}  // namespace qf::xa::gmc
