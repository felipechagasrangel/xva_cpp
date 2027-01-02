#pragma once
// Dos trades do usuário aos fluxos internos: CDI, flutuantes e o resto.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

// Fator de uma perna CDI vira: valor ao par por nó (leverage 1) + fluxos fixos e lognormais.
//  Com leverage 1,  E_t[D(t,T) A_[S,T]] = P(t,S)  se t < S, e  B(t)/B(S)  se t >= S. Logo
//     V(t) = N_j g_j B(t)/B(S_j) + sum_{l>j} P(t,S_l) N_l (g_l - 1)  [+ aditivo: N s tau P(t,T)]
//  e spread e amortização custam só fluxos fixos ("virtuais": o de S_l não é um pagamento, é
//  o que o próximo período vale acima do par).
template <class Fixed, class Log>
void GenericEngine::compile_cdi(const GenericCdiLeg& l, const std::string& id, std::vector<CdiLeg>& legs, Fixed&& fixed,
                 Log&& log) const {
    if (!l.amort.empty() && l.amort.size() != l.pay_dates.size())
        throw std::invalid_argument("Trade " + id + ": amort precisa de um valor por data de pagamento");
    if (!(l.spread > -1.0)) throw std::invalid_argument("Trade " + id + ": spread do CDI <= -100%");
    const double sign = l.notional < 0.0 ? -1.0 : 1.0, N0 = std::fabs(l.notional);
    double N = N0, S = l.start, paid = 0.0;
    CdiLeg o;
    o.reset.assign(nodes_.size(), 0);
    o.n.assign(nodes_.size(), 0.0);
    bool first = true;
    for (std::size_t j = 0; j < l.pay_dates.size(); ++j) {
        const double T = l.pay_dates[j], tau = T - S;
        if ((j > 0 || l.start != 0.0) && to_day(T, id) <= to_day(S, id))
            throw std::invalid_argument("Trade " + id + ": datas do CDI nao crescentes");
        const double am = j + 1 == l.pay_dates.size() ? N : l.amort.empty() ? 0.0 : l.amort[j];
        if (am < 0.0 || am > N * (1.0 + 1e-12)) throw std::invalid_argument("Trade " + id + ": amortizacao invalida");
        paid += l.amort.empty() ? am : l.amort[j];
        if (to_day(T, id) > 0) {
            const std::uint32_t p = node_for(T, id), s = to_day(S, id) <= 0 ? 0 : node_for(S, id);
            const bool comp = l.spread_kind == CdiSpread::Compounded;
            const double g = comp && l.spread != 0.0 ? std::pow(1.0 + l.spread, tau) : 1.0, a = sign * N;
            const double acc = s == 0 ? l.accrued : 1.0;
            if (!comp && l.spread != 0.0) fixed(p, a * l.spread * tau);
            if (l.leverage == 1.0) {
                if (first) o.begin = s;
                if (s > 0) fixed(s, first ? a * g : a * (g - 1.0));
                for (std::size_t i = s; i < nodes_.size(); ++i) o.reset[i] = s, o.n[i] = a * g * acc;
                o.end = p;
            } else {
                log(p, a * g * acc, std::vector<LogTerm>{{1.0 - l.leverage, p, false}, {l.leverage, s, false}});
                fixed(p, sign * (am - N));
            }
            first = false;
        }
        N -= am;
        S = T;
    }
    if (first) throw std::invalid_argument("Trade " + id + ": perna CDI sem datas futuras");
    if (std::fabs(paid - N0) > 1e-6 * N0) throw std::invalid_argument("Trade " + id + ": amortizacao nao soma o notional");
    if (o.end) legs.push_back(std::move(o));
}

// Perna flutuante -> um FloatFlow por período ainda por pagar
template <class Want, class SlotOf>
void GenericEngine::compile_float(const GenericFloatLeg& l, const std::string& id, std::vector<FloatFlow>& out, Want&& want, SlotOf&& slot) {
    auto bad = [&](const std::string& m) { return std::invalid_argument("Trade " + id + ": perna flutuante " + m); };
    const int months = tenor_months(l.tenor);
    const std::size_t p = mkt_.curve(l.curve), num = mkt_.curve(mkt_.numeraire);
    const std::size_t x = l.scalar.empty() ? kNone : mkt_.scalar(l.scalar);
    const std::size_t f = l.scalar.empty() ? num : mkt_.curve(mkt_.scalars[x].drift.foreign);
    const bool own = !mkt_.curves[p].discounted_by.empty();
    if ((own ? mkt_.drift_partner(p) : mkt_.base_of(p)) != mkt_.base_of(f))
        throw bad("com projecao (" + mkt_.curves[p].name + ") e desconto (" + mkt_.curves[f].name + ") de bases diferentes; use derived_curve ou discounted_by");
    if (l.pay_dates.empty() || !(l.accrued > 0.0) || !(l.basis > 0.0) || l.fixing_lag < 0) throw bad("mal definida");
    if (!l.amort.empty() && l.amort.size() != l.pay_dates.size()) throw bad("com amort de tamanho errado");
    if (!l.alpha.empty() && l.alpha.size() != l.pay_dates.size()) throw bad("com alpha de tamanho errado");
    if (l.fixings.size() > l.pay_dates.size()) throw bad("com mais fixings que periodos");
    const bool option = l.option != RateOption::None;
    const double w = l.option == RateOption::Floor ? -1.0 : 1.0;
    if (option && (l.principal || l.spread != 0.0)) throw bad("com cap ou floor: sem principal nem spread");
    const double sign = l.notional < 0.0 ? -1.0 : 1.0;
    double N = std::fabs(l.notional), S = l.start, paid = 0.0;
    for (std::size_t j = 0; j < l.pay_dates.size(); ++j) {
        const double E = l.pay_dates[j];
        const int s = to_day(S, id), e = to_day(E, id);
        if (e <= s) throw bad("com datas nao crescentes");
        const double am = !l.amort.empty() ? l.amort[j] : j + 1 == l.pay_dates.size() ? N : 0.0;
        if (am < 0.0 || am > N * (1.0 + 1e-12)) throw bad("com amortizacao invalida");
        paid += am;
        if (months) {  // meses de calendário têm de 18 a 23 dias úteis: folga de 5 dias por período
            const int want_days = months * kDaysPerBucket;
            if (e - s > want_days + 5 || (j > 0 && e - s < want_days - 5))
                throw bad("com periodo de " + std::to_string(e - s) + " dias uteis e tenor " + l.tenor);
        }
        if (e > 0) {
            const double alpha = l.period_alpha(j, S, E);
            FloatFlow o;
            o.pay = node_for(E, id);
            o.start = s <= 0 ? 0 : node_for(S, id);
            o.p = static_cast<std::uint32_t>(p);
            o.x = static_cast<std::uint32_t>(x);
            o.a = sign * N;
            o.b = option ? 0.0 : sign * (N * (l.spread * alpha - 1.0) + (l.principal ? am : 0.0));
            if (option) {
                o.w = w, o.strike = l.compounded_strike ? std::pow(1.0 + l.strike, E - S) : 1.0 + l.strike * alpha;
                if (!(l.strike > -1.0 && o.strike > 0.0)) throw bad("com strike invalido");
            }
            const std::optional<double> known = months && j < l.fixings.size() ? l.fixings[j] : std::nullopt;
            if (months) {
                const int u = s - l.fixing_lag;
                if (known) {
                    const double R = 1.0 + *known * alpha;
                    o.b += o.a * (option ? std::max(w * (R - o.strike), 0.0) : R), o.a = 0.0;
                } else if (s < 0) {
                    throw bad("com fixing passado sem valor");
                }
                o.fix = u <= 0 || known ? 0 : node_for(u / double(kDaysPerYear), id);
            } else {
                const auto it = std::find(proj_.begin(), proj_.end(), p);
                o.proj = static_cast<std::uint32_t>(it - proj_.begin());
                if (it == proj_.end()) proj_.push_back(p);
                if (s <= 0) o.a *= l.accrued, o.strike /= l.accrued;
            }
            want(f, o.pay);
            o.s_pay = slot(f, o.pay);
            if (o.a != 0.0) {
                want(p, o.pay);
                o.s_end = slot(p, o.pay);
                if (o.start > 0) want(p, o.start), o.s_start = slot(p, o.start);
                if (option && o.s_pay != kNone) {  // segunda passada
                    Caplet q;
                    q.c = static_cast<std::uint32_t>(mkt_.base_of(p)), q.start = o.start, q.pay = o.pay, q.end = months ? o.fix : o.pay;
                    q.continuous = !months && cfg_.intramonth;
                    const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_;
                    q.var = rate_variance(pm, q, pm.curves[q.c].vol);
                    q.begin = n_conv_, n_conv_ += o.pay;
                    o.opt = static_cast<std::uint32_t>(caplets_.size());
                    caplets_.push_back(std::move(q));
                }
            }
            out.push_back(o);
        }
        N -= am;
        S = E;
    }
    if (std::fabs(paid - std::fabs(l.notional)) > 1e-6 * std::fabs(l.notional)) throw bad("com amortizacao que nao soma o notional");
}

inline void GenericEngine::compile_trades() {
    const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_;
    const VolState vol = vols_of(pm);
    fixing_at_.assign(nodes_.size(), {});
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> slot_id;  // (curva, nó), ordenado
    auto want = [&](std::size_t c, std::uint32_t n) { slot_id.try_emplace({static_cast<std::uint32_t>(c), n}, 0u); };
    for (int pass = 0; pass < 2; ++pass) {  // 0: descobre os slots; 1: monta os trades
        if (pass == 1) {
            slot_begin_.assign(mkt_.curves.size() + 1, 0);
            for (auto& [key, id] : slot_id) {
                id = static_cast<std::uint32_t>(slots_.size());
                const int d = nodes_[key.second];
                slots_.push_back({key.first, key.second, static_cast<std::uint32_t>(d / kDaysPerBucket),
                                  (d % kDaysPerBucket) / double(kDaysPerYear)});
                ++slot_begin_[key.first + 1];
            }
            for (std::size_t c = 0; c < mkt_.curves.size(); ++c) slot_begin_[c + 1] += slot_begin_[c];
        }
        auto slot = [&](std::size_t c, std::uint32_t n) { return slot_id.at({static_cast<std::uint32_t>(c), n}); };
        std::size_t k = 0;
        for (std::size_t n = 0; n < sets_.size(); ++n) {
            if (pass == 1) ns_begin_.push_back(static_cast<std::uint32_t>(k));
            for (std::size_t at = 0; at < sets_[n].trades.size(); ++at) {
                const GenericTrade& t = sets_[n].trades[at];
                const Role role = roles_[n][at];
                auto phi = [&](std::size_t x, double T, std::optional<double> reset = {}) { return pass ? phi_index(n, role, t, x, T, reset) : kNone; };
                TradeC tc;
                tc.ns = static_cast<std::uint32_t>(n);
                tc.group = trade_group_[k++];
                std::vector<Flow> fl;
                const std::size_t num = mkt_.curve(mkt_.numeraire);
                auto fixed_flow = [&](std::uint32_t p, double a) {
                    if (a == 0.0) return;
                    Flow o;
                    o.pay = p;
                    o.a = a;
                    want(num, p);
                    if (pass == 1) o.s_pay = slot(num, p);
                    fl.push_back(o);
                };
                auto add_log = [&](std::uint32_t p, const std::vector<LogTerm>& raw, std::uint32_t x = kNone) -> std::uint32_t {
                    std::vector<LogTerm> terms;  // junta os iguais: Q_T - D_T + D_T = Q_T
                    for (LogTerm t : raw) {
                        if (t.index && t.x == kNone) t.x = x;
                        auto it = std::find_if(terms.begin(), terms.end(),
                                               [&](const LogTerm& q) { return q.node == t.node && q.index == t.index && q.x == t.x; });
                        if (it == terms.end()) terms.push_back(t); else it->c += t.c;
                    }
                    std::erase_if(terms, [](const LogTerm& t) { return t.c == 0.0; });
                    for (auto& t : terms) {
                        const std::size_t c = t.index ? mkt_.curve(mkt_.scalars[t.x].drift.foreign) : num;
                        if (t.node == 0) continue;
                        want(c, t.node);
                        if (pass == 1) t.slot = slot(c, t.node);
                    }
                    if (pass == 0) return kNone;
                    auto K = log_convexity(pm, terms, vol);
                    logs_.push_back({std::move(terms), std::move(K), n_conv_, p});
                    n_conv_ += p;
                    return static_cast<std::uint32_t>(logs_.size() - 1);
                };
                auto log_flow = [&](std::uint32_t p, double a, const std::vector<LogTerm>& raw, std::uint32_t x = kNone) {
                    Flow o;
                    o.kind = FlowKind::Log;
                    o.pay = p;
                    o.a = a;
                    o.x = x;
                    want(num, p);
                    if (pass == 1) o.s_pay = slot(num, p);
                    o.log = add_log(p, raw, x);
                    fl.push_back(o);
                    tc.maturity = std::max(tc.maturity, p);
                };
                for (const auto& f : t.flows) {
                    if (to_day(f.t_pay, t.id) <= 0) continue;  // já liquidado
                    Flow o;
                    o.pay = node_for(f.t_pay, t.id);
                    o.a = f.amount;
                    if (!(f.vol_scale > 0.0)) throw std::invalid_argument("Trade " + t.id + ": vol_scale > 0");
                    o.vs = f.option ? f.vol_scale * f.vol_scale : 1.0;
                    const std::size_t c = mkt_.curve(f.curve);
                    if (!mkt_.curves[c].discounted_by.empty()) throw std::invalid_argument("Trade " + t.id + ": a curva " + f.curve + " e de projecao, e nao desconta fluxos");
                    want(c, o.pay);
                    if (pass == 1) o.s_pay = slot(c, o.pay);
                    if (!f.credit.empty() || f.cash) {
                        const bool fgn = !f.scalar.empty();
                        if (f.option || !f.per.empty() || !f.average.empty() || f.t_fix || f.fixing || f.t_reset || f.reset_fixing || f.barrier || f.lookback || f.american || (!f.credit.empty() && (f.cash || !t.reference || t.reference->curve != f.credit)))
                            throw std::invalid_argument("Trade " + t.id + ": fluxo de credito e fixo, de um trade com a mesma referencia");
                        if (fgn && (!mkt_.scalars[mkt_.scalar(f.scalar)].drift.rate_differential || mkt_.curve(mkt_.scalars[mkt_.scalar(f.scalar)].drift.dom) != num))
                            throw std::invalid_argument("Trade " + t.id + ": fluxo de credito pede cambio contra o numerario");
                        if (!f.cash && (mkt_.curve(mkt_.curves[mkt_.curve(f.credit)].credit_of) != c || c != (fgn ? mkt_.curve(mkt_.scalars[mkt_.scalar(f.scalar)].drift.foreign) : num)))
                            throw std::invalid_argument("Trade " + t.id + ": o desconto do fluxo de credito e a curva da moeda dele, a mesma da hazard");
                        o.kind = f.cash ? FlowKind::Cash : FlowKind::Credit;
                        if (fgn) o.x = static_cast<std::uint32_t>(mkt_.scalar(f.scalar)), o.phi = phi(o.x, f.t_pay);
                        if (!f.cash) {
                            if (f.t_alive > f.t_pay) throw std::invalid_argument("Trade " + t.id + ": t_alive <= t_pay");
                            o.fix = to_day(f.t_alive, t.id) > 0 ? node_for(f.t_alive, t.id) : 0;
                            const std::size_t h = mkt_.curve(f.credit);
                            if (o.fix) want(h, o.fix);
                            if (pass == 1 && o.fix) o.s_dom = slot(h, o.fix);
                        }
                        fl.push_back(o);
                        tc.maturity = std::max(tc.maturity, o.pay);
                        continue;
                    }
                    if (!f.per.empty()) {
                        if (c != num) throw std::invalid_argument("Trade " + t.id + ": razao pede desconto na curva do numerario");
                        if (f.ratio_fx == RatioFx::Daily) {
                            compile_daily(f, t.id, o, want, [&](std::size_t q, std::uint32_t m) { return pass ? slot(q, m) : kNone; }, pass == 1);
                            if (o.kind == FlowKind::Daily) o.phi = phi(ratio_per(f), f.average.back().t);
                            fl.push_back(o);
                            tc.maturity = std::max(tc.maturity, o.pay);
                            continue;
                        }
                        const double T = compile_ratio(f, t.id, o, add_log, pass == 1);
                        if (o.kind == FlowKind::Ratio && o.rfx != RatioFx::Fixed) o.phi = phi(ratio_per(f), T);
                        fl.push_back(o);
                        tc.maturity = std::max(tc.maturity, o.pay);
                        continue;
                    }
                    if (!f.average.empty()) {
                        compile_average(f, t.id, o, want, [&](std::size_t q, std::uint32_t m) { return pass ? slot(q, m) : kNone; }, pass == 1);
                        if (o.kind == FlowKind::Asian) o.phi = phi(o.x, f.t_fix.value_or(f.average.back().t));
                        fl.push_back(o);
                        tc.maturity = std::max(tc.maturity, o.pay);
                        continue;
                    }
                    const double tf = f.t_fix.value_or(f.t_pay);
                    std::optional<Barrier> bar = f.barrier;
                    if (f.american && (bar || f.lookback || !f.option || f.scalar.empty() || c != num || !mkt_.scalars[mkt_.scalar(f.scalar)].drift.rate_differential || mkt_.curve(mkt_.scalars[mkt_.scalar(f.scalar)].drift.dom) != num))
                        throw std::invalid_argument("Trade " + t.id + ": americana so em opcao simples de cambio ou de ativo com juro dos dois lados, paga na moeda do numerario");
                    const bool peak_max = f.call != f.floating_strike;
                    if (f.lookback) {
                        if (bar || !f.option || f.scalar.empty() || f.t_reset || f.reset_fixing || c != num || f.lookback->extreme < 0.0)
                            throw std::invalid_argument("Trade " + t.id + ": lookback so em opcao europeia sobre um ativo, sem barreira, paga na moeda do numerario");
                        if (to_day(tf, t.id) <= 0) {
                            if (!f.fixing || !(f.lookback->extreme > 0.0)) throw std::invalid_argument("Trade " + t.id + ": lookback ja fixada pede o fixing e o extremo observado");
                            const double s = peak_max ? 1.0 : -1.0, M = s * std::max(s * f.lookback->extreme, s * *f.fixing);
                            o.a *= std::max(s * (M - (f.floating_strike ? *f.fixing : f.strike)), 0.0);
                            fl.push_back(o);
                            tc.maturity = std::max(tc.maturity, o.pay);
                            continue;
                        }
                    } else if (f.floating_strike) throw std::invalid_argument("Trade " + t.id + ": strike flutuante so em media e lookback");
                    if (bar) {
                        if (!f.option || f.scalar.empty() || f.t_reset || f.reset_fixing || c != num || !(bar->level > 0.0))
                            throw std::invalid_argument("Trade " + t.id + ": barreira > 0, e so em opcao europeia sobre um ativo, paga na moeda do numerario");
                        if (to_day(tf, t.id) > 0) {
                            const double S0 = mkt_.scalars[mkt_.scalar(f.scalar)].S0;
                            bar->touched = bar->touched || (bar->up ? S0 >= bar->level : S0 <= bar->level);
                        }
                        if (bar->touched != bar->in && (bar->touched || to_day(tf, t.id) <= 0)) {  // morreu: um fluxo de zero, até o pagamento
                            fixed_flow(o.pay, 0.0);
                            continue;
                        }
                        if (bar->touched || to_day(tf, t.id) <= 0) bar.reset();  // virou a opção comum
                    }
                    if (f.t_reset || f.reset_fixing) {
                        const double tr = f.t_reset.value_or(0.0);
                        if (f.option || f.scalar.empty() || c != num)
                            throw std::invalid_argument("Trade " + t.id + ": reset pede ativo, sem opcao e na curva do numerario");
                        const std::size_t x = mkt_.scalar(f.scalar);
                        const auto& dr = mkt_.scalars[x].drift;
                        if (!dr.rate_differential || mkt_.curve(dr.dom) != num)
                            throw std::invalid_argument("Trade " + t.id + ": reset pede RateDifferential contra o numerario");
                        if (tr > tf || tf > f.t_pay) throw std::invalid_argument("Trade " + t.id + ": t_reset <= t_fix <= t_pay");
                        std::vector<LogTerm> q{{1.0, o.pay, false}};
                        if (to_day(tr, t.id) <= 0) {
                            if (!f.reset_fixing) throw std::invalid_argument("Trade " + t.id + ": reset passado sem valor");
                            o.a /= *f.reset_fixing;
                        } else {
                            const std::uint32_t s = node_for(tr, t.id);
                            q.push_back({-1.0, s, true}), q.push_back({1.0, s, false});
                        }
                        if (to_day(tf, t.id) <= 0) {  // as duas pontas conhecidas: fluxo fixo
                            if (!f.fixing) throw std::invalid_argument("Trade " + t.id + ": fixing passado sem valor");
                            fixed_flow(o.pay, o.a * *f.fixing);
                            tc.maturity = std::max(tc.maturity, o.pay);
                            continue;
                        }
                        const std::uint32_t u = node_for(tf, t.id);
                        q.push_back({1.0, u, true}), q.push_back({-1.0, u, false});
                        log_flow(o.pay, o.a, q, static_cast<std::uint32_t>(x));
                        fl.back().phi = phi(x, tf, to_day(tr, t.id) <= 0 ? std::nullopt : std::optional<double>(tr));
                        continue;
                    }
                    if (f.scalar.empty()) {
                        if (f.option) throw std::invalid_argument("Trade " + t.id + ": opcao sem ativo");
                    } else if (to_day(tf, t.id) <= 0) {  // fixing passado: vira fluxo fixo
                        if (!f.fixing) throw std::invalid_argument("Trade " + t.id + ": fixing passado sem valor");
                        o.a *= f.option ? std::max((f.call ? 1.0 : -1.0) * (*f.fixing - f.strike), 0.0) : *f.fixing;
                    } else {
                        const std::size_t x = mkt_.scalar(f.scalar);
                        const auto& sc = mkt_.scalars[x];
                        o.kind = f.option ? FlowKind::Option : FlowKind::Scalar;
                        o.x = static_cast<std::uint32_t>(x);
                        o.fix = node_for(tf, t.id);
                        o.phi = phi(x, tf);
                        if (o.fix > o.pay) throw std::invalid_argument("Trade " + t.id + ": fixing depois do pagamento");
                        o.strike = f.strike;
                        o.w = f.call ? 1.0 : -1.0;
                        o.mu = sc.drift.mu;
                        o.fx = sc.drift.rate_differential;
                        if (bar) {
                            o.level = bar->level;
                            if (pass == 1) {
                                o.bar = static_cast<std::uint32_t>(barriers_.size());
                                barriers_.push_back({o.x, o.fix, std::log(bar->level), bar->up, bar->in, bar->daily});
                            }
                        }
                        if (f.american && pass == 1) {
                            o.bar = static_cast<std::uint32_t>(barriers_.size());
                            barriers_.push_back({o.x, o.fix, 0.0, f.call, false, true, true, f.strike});  // decide-se uma vez por dia
                        }
                        if (f.lookback) {
                            o.phi0 = pass ? phi_index(n, role, t, x, tf, {}, true) : kNone;
                            if (pass == 1) {
                                o.look = static_cast<std::uint32_t>(lookbacks_.size());
                                lookbacks_.push_back({o.x, o.fix, peak_max, f.floating_strike, f.lookback->daily, f.lookback->extreme});
                            }
                        }
                        if (f.option && !(sc.vol > 0.0 && (f.strike > 0.0 || (f.lookback && f.floating_strike))))
                            throw std::invalid_argument("Trade " + t.id + ": opcao pede vol > 0 e strike > 0");
                        if (o.fx) {
                            const std::size_t d = mkt_.curve(sc.drift.dom), g = mkt_.curve(sc.drift.foreign);
                            want(d, o.fix), want(g, o.fix);
                            if (pass == 1) o.s_dom = slot(d, o.fix), o.s_for = slot(g, o.fix);
                            if (pass == 1 && c == num && o.fix < o.pay) o.lag = cov_for(FlowKind::Scalar, {o.x}, {nodes_[o.fix]}, {1.0}, nodes_[o.pay]);
                            if (pass == 1 && f.option && !f.lookback && cfg_.option_rate_vol &&  // o extremo é do câmbio à vista, que não leva a vol dos juros do termo
                                mkt_.base_of(d) == num) {
                                ForwardVar q{o.x, o.fix, forward_variance(pm, o.x, o.fix, vol), n_conv_};
                                n_conv_ += o.fix;
                                o.fwd = static_cast<std::uint32_t>(forwards_.size());
                                forwards_.push_back(std::move(q));
                            }
                        }
                    }
                    fl.push_back(o);
                    tc.maturity = std::max(tc.maturity, o.pay);
                }
                std::vector<CdiLeg> legs;
                for (const auto& l : t.cdi) {
                    compile_cdi(l, t.id, legs, fixed_flow, log_flow);
                    for (double d : l.pay_dates)
                        if (to_day(d, t.id) > 0) tc.maturity = std::max(tc.maturity, node_for(d, t.id));
                }
                std::vector<FloatFlow> rates;
                for (const auto& l : t.floats)
                    compile_float(l, t.id, rates, want, [&](std::size_t c, std::uint32_t n) { return pass ? slot(c, n) : kNone; });
                for (const auto& r : rates) tc.maturity = std::max(tc.maturity, r.pay);
                if (pass == 0) continue;
                for (auto& r : rates)
                    if (r.x != kNone) r.phi = phi(r.x, node_time(r.pay));
                tc.r0 = static_cast<std::uint32_t>(floats_.size());
                for (const auto& r : rates) {
                    if (r.fix != kNone && r.a != 0.0) fixing_at_[r.fix].push_back(static_cast<std::uint32_t>(floats_.size()));
                    floats_.push_back(r);
                }
                tc.r1 = static_cast<std::uint32_t>(floats_.size());
                std::stable_sort(fl.begin(), fl.end(), [](const Flow& a, const Flow& b) { return a.pay < b.pay; });
                tc.f0 = static_cast<std::uint32_t>(flows_.size());
                flows_.insert(flows_.end(), fl.begin(), fl.end());
                tc.f1 = static_cast<std::uint32_t>(flows_.size());
                tc.l0 = static_cast<std::uint32_t>(legs_.size());
                for (auto& l : legs) legs_.push_back(std::move(l));
                tc.l1 = static_cast<std::uint32_t>(legs_.size());
                if (t.extinguisher) {
                    tc.alive = static_cast<std::uint32_t>(alive_.size());
                    for (std::uint32_t i = 0; i < nodes_.size(); ++i) alive_.push_back(std::exp(t.extinguisher->hazard.integral(node_time(i))));
                    if (!(alive_.back() < 1e200)) throw std::invalid_argument("Trade " + t.id + ": extinguisher com hazard alta demais");
                }
                tc.share = role.share;
                trades_.push_back(tc);
            }
        }
    }
    ns_begin_.push_back(static_cast<std::uint32_t>(trades_.size()));
}

}  // namespace qf::xa::gmc
