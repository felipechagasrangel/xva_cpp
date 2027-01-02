#pragma once
// Validação, grade de datas, grupos de colateral, fatores e pesos das medidas.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "qf/xasset/linalg.hpp"
#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

inline void GenericEngine::validate_market() {
    if (cfg_.n_paths == 0 || cfg_.batch == 0) throw std::invalid_argument("GenericConfig: n_paths e batch > 0");
    if (!(cfg_.mta_smooth >= 0.0 && cfg_.mta_smooth <= 1.0))
        throw std::invalid_argument("GenericConfig: mta_smooth entre 0 e 1");
    if (cfg_.path_values_by_set && cfg_.funding != FundingScope::NettingSet) throw std::invalid_argument("GenericConfig: path_values_by_set pede FundingScope::NettingSet");
    if (cfg_.antithetic && cfg_.n_paths % 2) throw std::invalid_argument("GenericConfig: antithetic pede n_paths par");
    for (std::size_t s : cfg_.trace)
        if (s >= cfg_.n_paths) throw std::invalid_argument("GenericConfig: trace alem de n_paths");
    if (sets_.empty()) throw std::invalid_argument("GenericEngine: sem netting sets");
    if (cfg_.grid == GridKind::FromCsa) {  // a partir daqui, config().grid diz a grade usada
        int often = kDaysPerBucket;
        for (const auto& s : sets_)
            for (const auto& t : s.trades)
                if (const auto& c = t.csa ? t.csa : s.csa) often = std::min(often, c->margin_frequency_days);
        cfg_.grid = GridKind::Daily;
        for (GridKind g : {GridKind::Weekly, GridKind::Biweekly, GridKind::Monthly})
            if (grid_step(g) <= often) cfg_.grid = g;
    }
    auto step_curve = [](const StepCurve& c, const char* what) {
        if (c.values.size() != c.edges.size() + 1)
            throw std::invalid_argument(std::string(what) + ": values precisa ter um elemento a mais que edges");
    };
    for (const auto& s : sets_) step_curve(s.hazard, "hazard da contraparte");
    step_curve(cfg_.own.hazard, "hazard proprio");
    step_curve(fund_.borrow, "borrow");
    step_curve(fund_.lend, "lend");
    step_curve(cfg_.col_spread_rec, "col_spread_rec");
    step_curve(cfg_.col_spread_post, "col_spread_post");
    std::set<std::string> names;
    for (const auto& c : mkt_.curves) {
        if (!names.insert(c.name).second) throw std::invalid_argument("GenericMarket: nome repetido " + c.name);
        if (c.derived()) {
            if (mkt_.curves[mkt_.curve(c.base_curve)].derived())
                throw std::invalid_argument("Curva " + c.name + ": a base nao pode ser derivada");
            continue;
        }
        if (std::fabs(c.h * kDaysPerYear - kDaysPerBucket) > 1e-9)
            throw std::invalid_argument("Curva " + c.name + ": so h = 1/12 (21 dias uteis)");
        if (c.vol.empty()) throw std::invalid_argument("Curva " + c.name + ": sem fatores de vol");
        for (const auto& row : c.vol)
            if (row.size() < c.f0.size()) throw std::invalid_argument("Curva " + c.name + ": vol com poucos tenors");
        if (c.drift == CurveDrift::Provided && c.mu.size() < c.f0.size())
            throw std::invalid_argument("Curva " + c.name + ": drift fornecido com poucos tenors");
        if (c.discounted_by.empty()) continue;
        const auto& d = mkt_.curves[mkt_.base_of(mkt_.curve(c.discounted_by))];
        if (&d == &c || !d.discounted_by.empty() || !d.credit_of.empty() || !c.credit_of.empty() || c.name == mkt_.numeraire)
            throw std::invalid_argument("Curva " + c.name + ": discounted_by e a curva que desconta os fluxos dela");
        if (c.drift != CurveDrift::Discrete) throw std::invalid_argument("Curva " + c.name + ": projecao so com drift calculado");
    }
    for (const auto& x : mkt_.scalars) {
        if (!names.insert(x.name).second) throw std::invalid_argument("GenericMarket: nome repetido " + x.name);
        if (!(x.S0 > 0.0) || x.vol < 0.0) throw std::invalid_argument("Ativo " + x.name + ": S0 > 0 e vol >= 0");
        if (const auto& q = x.vol_shape; !q.values.empty() || !q.edges.empty()) {
            step_curve(q, ("Ativo " + x.name + ": vol_shape").c_str());
            double a = 0.0;
            for (double e : q.edges) {
                if (!(e > a) || std::fabs(12.0 * e - std::round(12.0 * e)) > 1e-6) throw std::invalid_argument("Ativo " + x.name + ": as faixas de vol mudam em meses inteiros, em ordem");
                a = e;
            }
            for (double v : q.values)
                if (!(v >= 0.0)) throw std::invalid_argument("Ativo " + x.name + ": vol negativa numa faixa");
        }
    }
    if (const auto* p = mkt_.pricing.get()) {
        auto same = [](const auto& a, const auto& b) { return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) { return x.name == y.name; }); };
        if (!same(p->curves, mkt_.curves) || !same(p->scalars, mkt_.scalars)) throw std::invalid_argument("GenericMarket: o mercado de apreco tem outras curvas ou ativos");
        for (const auto& c : p->curves)
            for (const auto& row : c.vol)
                if (row.size() < c.f0.size()) throw std::invalid_argument("Curva " + c.name + ": vol de apreco com poucos tenors");
    }
    if (mkt_.curves[mkt_.curve(mkt_.numeraire)].derived())
        throw std::invalid_argument("GenericMarket: o numerario precisa ser curva-base");
    // quanto: sem ele, S P_for / B deixa de ser martingal
    std::set<std::string> explicit_quanto;
    for (const auto& c : mkt_.curves)
        if (!c.quanto_spot.empty()) explicit_quanto.insert(c.name);
    for (const auto& x : mkt_.scalars) {
        if (!x.drift.rate_differential) continue;
        for (const auto& n : {x.drift.dom, x.drift.foreign})
            if (!mkt_.curves[mkt_.curve(n)].discounted_by.empty()) throw std::invalid_argument("Ativo " + x.name + ": a curva " + n + " e so de projecao");
        auto& fc = mkt_.curves[mkt_.base_of(mkt_.curve(x.drift.foreign))];
        if (&fc == &mkt_.curves[mkt_.base_of(mkt_.curve(x.drift.dom))] || fc.drift == CurveDrift::Provided) continue;
        if (fc.quanto_spot.empty())
            fc.quanto_spot = x.name;
        else if (fc.quanto_spot != x.name && !explicit_quanto.count(fc.name))
            throw std::invalid_argument("Curva " + fc.name + ": estrangeira de dois cambios (" + fc.quanto_spot +
                                        ", " + x.name + "); informe quanto_spot");
    }
    // a projeção está na medida da moeda dela, como o desconto: leva o mesmo ajuste quanto
    for (std::size_t c = 0; c < mkt_.curves.size(); ++c)
        if (!mkt_.curves[c].discounted_by.empty()) mkt_.curves[c].quanto_spot = mkt_.curves[mkt_.drift_partner(c)].quanto_spot;
}

// A hazard de um CDS em dólar está na medida do dólar, como os juros dele: leva o mesmo ajuste quanto
inline void GenericEngine::validate_credit() {
    for (auto& c : mkt_.curves) {
        if (c.credit_of.empty()) continue;
        const auto& r = mkt_.curves[mkt_.base_of(mkt_.curve(c.credit_of))];
        if (c.derived() || !r.credit_of.empty() || !r.discounted_by.empty() || &r == &c) throw std::invalid_argument("Curva de hazard " + c.name + ": credit_of e a curva de juros da moeda");
        if (c.drift != CurveDrift::Discrete) throw std::invalid_argument("Curva de hazard " + c.name + ": so com drift calculado");
        c.quanto_spot = r.quanto_spot;
    }
}

inline int GenericEngine::to_day(double t, const std::string& what) {
    const double d = t * kDaysPerYear;
    const int i = static_cast<int>(std::lround(d));
    if (std::fabs(d - i) > 1e-6) throw std::invalid_argument(what + ": data fora da contagem de dias uteis/252");
    return i;
}

inline int GenericEngine::last_day(const GenericTrade& t) {
    int m = 0;
    for (const auto& f : t.flows) m = std::max(m, to_day(f.t_pay, t.id));
    for (const auto& l : t.cdi)
        for (double d : l.pay_dates) m = std::max(m, to_day(d, t.id));
    for (const auto& l : t.floats)
        for (double d : l.pay_dates) m = std::max(m, to_day(d, t.id));
    return m;
}
inline int GenericEngine::horizon(const GenericNettingSet& s) {
    int last = 0;
    for (const auto& t : s.trades) {
        const int m = last_day(t);
        if (m <= 0) throw std::invalid_argument("Trade " + t.id + ": vencido");
        last = std::max(last, m);
    }
    return (last + kDaysPerBucket - 1) / kDaysPerBucket * kDaysPerBucket;
}

inline void GenericEngine::compile_dates_and_groups() {
    int last = 0;
    for (const auto& ns : sets_) last = std::max(last, horizon(ns));
    const int step = grid_step(cfg_.grid);
    std::set<int> days{last}, expo;
    for (int by : {step, kDaysPerBucket})
        for (int d = 0; d < last; d += by) days.insert(d), expo.insert(d);
    // grupos de colateral: as mesmas regras de netting.hpp
    for (std::size_t n = 0, k = 0; n < sets_.size(); ++n) {
        const auto& ns = sets_[n];
        std::map<std::string, std::size_t> keys;
        for (std::size_t q = 0; q < ns.trades.size(); ++q) {
            const auto& t = ns.trades[q];
            const std::uint32_t kt = static_cast<std::uint32_t>(k++);
            trade_group_.push_back(kNone);
            if (!roles_[n][q].margin) continue;
            const Csa* c = t.csa ? &*t.csa : (ns.csa ? &*ns.csa : nullptr);
            if (!c) continue;
            const std::string key = !c->id.empty() ? c->id : (t.csa ? "trade:" + t.id : "ns:" + ns.id);
            const auto [it, fresh] = keys.emplace(key, groups_.size());
            if (fresh) {
                c->validate();
                if (c->margin_frequency_days < 1) throw std::invalid_argument("Csa: frequencia >= 1 dia");
                Group g;
                g.csa = *c;
                g.name = ns.id + "/" + key;
                g.ns = static_cast<std::uint32_t>(n);
                if (!t.csa) g.balance = ns.balance;
                groups_.push_back(std::move(g));
                for (int d : expo)
                    if (const int l = d - c->mpor_days; l >= 0) days.insert(every_date(*c) ? l : l - l % c->margin_frequency_days);
            } else if (!groups_[it->second].csa.same_terms(*c)) {
                throw std::invalid_argument("Netting set " + ns.id + ": CSA '" + key + "' com termos diferentes");
            }
            groups_[it->second].trades.push_back(kt);
            trade_group_.back() = static_cast<std::uint32_t>(it->second);
        }
    }
    for (const auto& ns : sets_)  // o dia da PTAX final
        for (const auto& t : ns.trades)
            for (const auto& f : t.flows)
                if (!f.per.empty() && !f.average.empty())
                    if (const int d = to_day(f.average.back().t, t.id); d > 0 && d <= last) days.insert(d);
    if (cfg_.event_nodes)
        for (const auto& ns : sets_)
            for (const auto& t : ns.trades) {
                auto add = [&](double x) {
                    if (const int d = to_day(x, t.id); d > 0 && d <= last) days.insert(d);
                };
                for (const auto& f : t.flows) {
                    add(f.t_pay);
                    if (f.t_fix) add(*f.t_fix);
                    if (f.t_reset) add(*f.t_reset);
                    if (!f.credit.empty()) add(f.t_alive);
                }
                for (const auto& l : t.cdi) {
                    add(l.start);
                    for (double d : l.pay_dates) add(d);
                }
                for (const auto& l : t.floats) {
                    const double lag = tenor_months(l.tenor) ? l.fixing_lag / double(kDaysPerYear) : 0.0;
                    double S = l.start;
                    for (double d : l.pay_dates) {
                        add(S), add(S - lag), add(d);
                        S = d;
                    }
                }
            }
    nodes_.assign(days.begin(), days.end());
    node_of_day_.assign(static_cast<std::size_t>(last) + 1, kNone);
    for (std::size_t i = 0; i < nodes_.size(); ++i) node_of_day_[nodes_[i]] = static_cast<std::uint32_t>(i);
    expo_of_node_.assign(nodes_.size(), kNone);
    for (int d : expo) {
        expo_of_node_[node_of_day_[d]] = static_cast<std::uint32_t>(expo_.size());
        expo_.push_back(node_of_day_[d]);
    }
    pfe_node_.clear(), pfe_row_.assign(nodes_.size(), kNone);
    for (std::uint32_t n : expo_)
        if (cfg_.pfe_grid || nodes_[n] % kDaysPerBucket == 0) pfe_row_[n] = static_cast<std::uint32_t>(pfe_node_.size()), pfe_node_.push_back(n);
    Mact_ = static_cast<std::size_t>(last / kDaysPerBucket);
}

// As chamadas de margem de cada grupo. Precisa do vencimento de cada trade (compile_trades)
inline void GenericEngine::compile_calls() {
    ring_ = 1;
    for (auto& g : groups_) {
        g.used_by.assign(nodes_.size(), {});
        // Entre duas chamadas o colateral fica parado, mas o do trade que vence volta com a liquidação. Sem isto, o saldo dele
        // sobraria até a próxima chamada, como um pico falso de exposição. Nesse dia, refaz-se a última chamada só com os vivos
        std::set<std::uint32_t> settled;
        for (std::uint32_t k : g.trades)
            if (const auto e = std::lower_bound(expo_.begin(), expo_.end(), trades_[k].maturity); e != expo_.end()) settled.insert(static_cast<std::uint32_t>(e - expo_.begin()));
        std::uint32_t last_call = kNone;
        int called = -1;
        for (std::size_t e = 0; e < expo_.size(); ++e) {
            const int d = nodes_[expo_[e]] - g.csa.mpor_days;
            std::uint32_t ln = d >= 0 ? node_of_day_[d] : kNone;
            bool call = every_date(g.csa);
            if (!call && d >= 0 && d / g.csa.margin_frequency_days > called) {  // a 1ª data da grade em que esta chamada já vale
                call = true, called = d / g.csa.margin_frequency_days;
                ln = node_of_day_[called * g.csa.margin_frequency_days];
            }
            if (ln == kNone) ln = last_call;  // fora do calendário, e o dia t - MPOR não é nó
            g.lag.push_back(ln);
            g.can_call.push_back(call);
            g.release.push_back(!g.can_call.back() && last_call != kNone && settled.count(static_cast<std::uint32_t>(e)));
            if (g.release.back()) g.lag.back() = ln = last_call;
            else if (g.can_call.back()) last_call = ln;
            if (ln == kNone) continue;
            g.used_by[ln].push_back(static_cast<std::uint32_t>(e));
            ring_ = std::max<std::size_t>(ring_, expo_[e] - ln + 1);
        }
    }
}

inline void GenericEngine::compile_factors() {
    const std::size_t C = mkt_.curves.size(), X = mkt_.scalars.size();
    curve_on_.assign(C, false);
    scalar_on_.assign(X, false);
    dom_.assign(X, 0);
    for_.assign(X, 0);
    for (std::size_t x = 0; x < X; ++x)
        if (mkt_.scalars[x].drift.rate_differential) {
            dom_[x] = mkt_.curve(mkt_.scalars[x].drift.dom);
            for_[x] = mkt_.curve(mkt_.scalars[x].drift.foreign);
        }
    num_ = mkt_.curve(mkt_.numeraire);
    curve_on_[num_] = true;
    auto use_curve = [&](const std::string& n) {
        const std::size_t c = mkt_.curve(n);
        curve_on_[c] = curve_on_[mkt_.base_of(c)] = curve_on_[mkt_.drift_partner(c)] = true;
    };
    for (const auto& ns : sets_)
        for (const auto& t : ns.trades)
            for (const auto& l : t.floats) {
                use_curve(l.curve);
                if (l.scalar.empty()) continue;
                const std::size_t x = mkt_.scalar(l.scalar);
                scalar_on_[x] = true;
                if (!mkt_.scalars[x].drift.rate_differential || mkt_.curve(mkt_.scalars[x].drift.dom) != num_)
                    throw std::invalid_argument("Trade " + t.id + ": perna flutuante pede cambio com RateDifferential contra o numerario");
                use_curve(mkt_.scalars[x].drift.foreign);
            }
    for (const auto& ns : sets_)
        for (const auto& t : ns.trades)
            for (const auto& f : t.flows) {
                use_curve(f.curve);
                if (!f.credit.empty()) {
                    const std::size_t c = mkt_.curve(f.credit);
                    use_curve(f.credit), use_curve(mkt_.curves[c].credit_of);
                    proj_of(c);
                }
                if (f.scalar.empty()) continue;
                if (!f.per.empty()) {
                    const std::size_t y = mkt_.scalar(f.per);
                    scalar_on_[y] = true;
                    use_curve(mkt_.scalars[y].drift.foreign);
                }
                const std::size_t x = mkt_.scalar(f.scalar);
                scalar_on_[x] = true;
                if (mkt_.scalars[x].drift.rate_differential) {
                    use_curve(mkt_.scalars[x].drift.dom);
                    use_curve(mkt_.scalars[x].drift.foreign);
                }
            }
    for (std::size_t c = 0; c < C; ++c)
        if (curve_on_[c] && mkt_.curves[c].tenors() < Mact_)
            throw std::invalid_argument("Curva " + mkt_.curves[c].name + ": menos tenors que o horizonte dos trades");

    // fatores ativos primeiro; os demais só entram com full_correlation
    fac_curve_.assign(C, 0);
    fac_scalar_.assign(X, 0);
    for (bool active : {true, false}) {
        if (!active && !cfg_.full_correlation) break;
        for (std::size_t c = 0; c < C; ++c) {
            if (mkt_.curves[c].derived() || curve_on_[c] != active) continue;
            fac_curve_[c] = factors_.size();
            for (std::size_t k = 0; k < mkt_.curves[c].vol.size(); ++k)
                factors_.push_back(mkt_.curves[c].factor_name(k));
        }
        for (std::size_t x = 0; x < X; ++x)
            if (scalar_on_[x] == active) {
                fac_scalar_[x] = factors_.size();
                factors_.push_back(mkt_.scalars[x].name);
            }
        if (active) n_active_ = factors_.size();
    }
    n_draw_ = factors_.size();
    L_ = mkt_.corr.cholesky(factors_);
    if (cfg_.stable_draws) {
        // draw() já entrega os choques correlacionados, na ordem do mercado: aqui L = identidade.
        // Um fator novo no FIM do mercado não muda os anteriores (a Cholesky é triangular).
        // Fator de vol zero (moeda sem curva própria) vai para o fim: assim, somar uma moeda ao mercado não muda as outras.
        // Pela mesma razão, as projeções com vol própria e as hazards de CDS vêm depois de tudo.
        std::vector<std::string> all, still, projected, credit;
        for (const auto& c : mkt_.curves)
            for (std::size_t k = 0; !c.derived() && k < c.vol.size(); ++k) {
                if (!c.credit_of.empty()) {
                    credit.push_back(c.factor_name(k));
                    continue;
                }
                if (!c.discounted_by.empty()) {
                    projected.push_back(c.factor_name(k));
                    continue;
                }
                const bool moves = std::any_of(c.vol[k].begin(), c.vol[k].end(), [](double v) { return v != 0.0; });
                (moves ? all : still).push_back(c.factor_name(k));
            }
        for (const auto& x : mkt_.scalars) all.push_back(x.name);
        all.insert(all.end(), still.begin(), still.end());
        all.insert(all.end(), projected.begin(), projected.end());
        all.insert(all.end(), credit.begin(), credit.end());
        Lall_ = mkt_.corr.cholesky(all);
        n_all_ = all.size();
        for (const auto& f : factors_)
            in_all_.push_back(static_cast<std::size_t>(std::find(all.begin(), all.end(), f) - all.begin()));
        for (std::size_t a = 0; a < n_draw_; ++a)
            for (std::size_t b = 0; b < n_draw_; ++b) L_[a * n_draw_ + b] = a == b ? 1.0 : 0.0;
    }

    // vol dos ativos: faixa de cada passo e variância acumulada por dia
    sig_begin_.assign(X, 0);
    seg_at_.assign(X * nodes_.size(), 0);
    seg_end_.clear(), sg_.clear(), wvar_.assign(X, {});
    for (std::size_t x = 0; x < X; ++x) {
        const auto& sc = mkt_.scalars[x];
        sig_begin_[x] = sg_.size();
        for (std::size_t b = 0; b < sc.vol_steps(); ++b) {
            sg_.push_back(sc.sigma(b));
            seg_end_.push_back(b < sc.vol_shape.edges.size() ? static_cast<int>(std::lround(12.0 * sc.vol_shape.edges[b])) * kDaysPerBucket : std::numeric_limits<int>::max());
        }
        std::size_t b = 0;
        for (std::size_t i = 0; i < nodes_.size(); ++i) {
            while (nodes_[i] >= seg_end_[sig_begin_[x] + b]) ++b;
            seg_at_[x * nodes_.size() + i] = static_cast<std::uint32_t>(b);
        }
        if (sc.vol_steps() == 1) continue;
        b = 0;
        wvar_[x].assign(1, 0.0);
        for (int d = 0; d < nodes_.back(); ++d) {
            while (d >= seg_end_[sig_begin_[x] + b]) ++b;
            wvar_[x].push_back(wvar_[x].back() + sc.sigma(b) * sc.sigma(b) / kDaysPerYear);
        }
    }

    // variância de apreço, se for outra
    price_var_.clear();
    if (mkt_.pricing)
        for (const auto& sc : mkt_.pricing->scalars) {
            PriceVar& v = price_var_.emplace_back();
            v.flat = sc.sigma(0) * sc.sigma(0);
            if (sc.vol_steps() == 1) continue;
            v.sum.assign(1, 0.0);
            for (int d = 0; d < nodes_.back(); ++d) {
                const double g = sc.sigma(sc.vol_shape.bucket(d / double(kDaysPerYear)));
                v.sum.push_back(v.sum.back() + g * g / kDaysPerYear);
            }
        }

    // drifts (não dependem de f0: a compilação serve para qualquer estado inicial)
    mu_.resize(C);
    const VolState vol = vols();
    vol_begin_.assign(C, 0);
    n_vol_ = 0;
    for (std::size_t c = 0; c < C; ++c) {
        const auto& cv = mkt_.curves[c];
        if (!curve_on_[c] || cv.derived()) continue;
        if (cv.drift == CurveDrift::Provided) {
            mu_[c] = cv.mu;
            continue;
        }
        mu_[c] = drift_of<double>(c, vol);
    }
    mu_begin_.assign(C, 0);
    n_mu_ = 0;
    for (std::size_t c = 0; c < C; ++c) {
        mu_begin_[c] = n_mu_, n_mu_ += mu_steps(c) * Mact_;
        vol_begin_[c] = n_vol_;
        if (curve_on_[c]) n_vol_ += mkt_.curves[c].vol.size() * Mact_;
    }
}

// Conta que capitaliza a curva c, e a posição dela em proj_
inline std::uint32_t GenericEngine::proj_of(std::size_t c) {
    const auto it = std::find(proj_.begin(), proj_.end(), c);
    const auto at = static_cast<std::uint32_t>(it - proj_.begin());
    if (it == proj_.end()) proj_.push_back(c);
    return at;
}

inline std::vector<double> GenericEngine::own_correlation(std::size_t c) const {
    std::vector<std::string> own;
    for (std::size_t k = 0; k < mkt_.curves[c].vol.size(); ++k) own.push_back(mkt_.curves[c].factor_name(k));
    return mkt_.corr.submatrix(own);
}

inline std::uint32_t GenericEngine::node_for(double t, const std::string& id) const {
    const int d = to_day(t, id);
    if (d < 0 || d >= static_cast<int>(node_of_day_.size()) || node_of_day_[d] == kNone ||
        (!cfg_.event_nodes && d % kDaysPerBucket && d % grid_step(cfg_.grid)))
        throw std::invalid_argument("Trade " + id + ": data fora da grade (use event_nodes ou a grade diaria)");
    return node_of_day_[d];
}

inline void GenericEngine::compile_weights() {
    t_.clear();
    for (std::uint32_t n : expo_) t_.push_back(node_time(n));
    t_.push_back(nodes_.back() / double(kDaysPerYear));
    n_fund_ = cfg_.funding == FundingScope::Portfolio ? 1 : sets_.size();
    XvaCurves c = xva_curves();
    c.hazard.clear(), c.lgd.clear();
    for (const auto& s : sets_) c.hazard.push_back(s.hazard), c.lgd.push_back(s.lgd);
    wt_ = xva_weights(t_, c);
    compile_worlds();
}

}  // namespace qf::xa::gmc
