#pragma once
// O kernel de preço V_k(t_i) e o adjunto dele escrito à mão (scatter).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <type_traits>

#include "qf/xasset/netting.hpp"
#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

// ---- o kernel de preço: V_k(t_i), em moeda de t_i -----------------------------
template <class T>
T GenericEngine::forward_of(const Work<T>& w, const Flow& f, std::size_t i) const {
    const T& s = w.S[f.x * nodes_.size() + i];
    if (f.fx && f.lag != kNone) return s * w.df[f.s_for] / w.df[f.s_dom] * lag_factor(w, f.lag, i, 0);
    if (f.fx) return s * w.df[f.s_for] / w.df[f.s_dom];
    return f.mu == 0.0 ? s : s * std::exp(f.mu * (node_time(f.fix) - node_time(i)));
}

template <class T>
T GenericEngine::log_value(const Work<T>& w, const Flow& f, std::size_t i) const {
    return aad::exp(log_exponent(w, f.log, i)) * f.a;
}

template <class T>
T GenericEngine::log_exponent(const Work<T>& w, std::uint32_t at, std::size_t i) const {
    const LogFlow& l = logs_[at];
    T e(l.K[i]);
    if constexpr (std::is_same_v<T, aad::Number>)
        if (w.tv) e = w.tv->K[at][i];
    for (const auto& t : l.terms) {
        const std::size_t n = std::min<std::size_t>(i, t.node);
        if (t.index) e += aad::log(w.S[t.x * nodes_.size() + n]) * t.c;
        e += (i < t.node ? T(aad::log(w.df[t.slot])) : T(w.lnB[i] - w.lnB[t.node])) * t.c;
    }
    return e;
}

// ln R esperado em t_i (exato: ver GenericFloatLeg)
template <class T>
T GenericEngine::log_growth(const Work<T>& w, std::uint32_t j, std::size_t i) const {
    const FloatFlow& f = floats_[j];
    if (f.fix != kNone && i > f.fix) return w.lnR[j];
    T g = -aad::log(w.df[f.s_end]);
    if (i < f.start) return g + aad::log(w.df[f.s_start]);
    if (f.fix == kNone) g += w.lnBp[f.proj * nodes_.size() + i] - w.lnBp[f.proj * nodes_.size() + f.start];
    return g;
}

// E[ max( +-(R - strike), 0 ) ] visto do nó i, por unidade de N
template <class T>
T GenericEngine::caplet_value(const Work<T>& w, const FloatFlow& f, std::uint32_t j, std::size_t i) const {
    const T F = aad::exp(log_growth(w, j, i));
    const Caplet& q = caplets_[f.opt];
    if (!(q.var[i] > kKnownRate)) return aad::positive_part(T((F - f.strike) * f.w));
    auto black = [&](const auto& sd) {
        const T d1 = aad::log(F / f.strike) / sd + 0.5 * sd;
        return aad::positive_part(T((F * aad::normal_cdf(T(d1 * f.w)) - f.strike * aad::normal_cdf(T((d1 - sd) * f.w))) * f.w));  // o arredondamento, muito fora do dinheiro, pode dar -1e-323
    };
    if constexpr (std::is_same_v<T, aad::Number>)
        if (w.tv) return black(T(aad::sqrt(w.tv->rate[f.opt][i])));
    return black(std::sqrt(q.var[i]));
}

template <class T>
T GenericEngine::price(Work<T>& w, std::size_t k, std::size_t i) const {
    const TradeC& t = trades_[k];
    T v(0.0);
    std::uint32_t& q = w.first[k];
    while (q < t.f1 && flows_[q].pay <= i) ++q;
    for (std::uint32_t j = q; j < t.f1; ++j) {
        Flow shifted;
        const Flow& f = at_node(flows_[j], i, shifted);
        const T& P = w.df[f.s_pay];
        if (f.kind == FlowKind::Fixed) {
            v += P * f.a;
        } else if (f.kind == FlowKind::Credit || f.kind == FlowKind::Cash) {
            T c(f.a);
            if (f.x != kNone) c = c * w.S[f.x * nodes_.size() + i];
            if (f.kind == FlowKind::Credit) c = c * P;
            if (i < f.fix) c = c * w.df[f.s_dom];
            v += c;
        } else if (f.kind == FlowKind::Log) {
            v += log_value(w, f, i);
        } else if (f.kind == FlowKind::Ratio) {
            if constexpr (std::is_same_v<T, double>) v += ratio_value(w, f, i, ratio_var_[f.ratio]);
            else v += ratio_value(w, f, i, w.tv ? w.tv->ratio[f.ratio] : ratio_const_[f.ratio]);
        } else if (f.kind == FlowKind::Daily) {
            if constexpr (std::is_same_v<T, double>) v += daily_value(w, f, i, daily_var_[f.ratio]);
            else v += daily_value(w, f, i, w.tv ? w.tv->daily[f.ratio] : daily_const_[f.ratio]);
        } else if (f.kind == FlowKind::Asian) {
            if constexpr (std::is_same_v<T, aad::Number>) {
                if (w.tv) {
                    v += asian_value(w, f, i, [&](int a, int b) { return variance(w.tv->vol.sigma[f.x], f.x, a, b); }, f.cov == kNone ? nullptr : &w.tv->cov[f.cov]);
                    continue;
                }
            }
            v += asian_value(w, f, i, [&](int a, int b) { return price_variance(f.x, a, b); }, f.cov == kNone ? nullptr : &covs_[f.cov].var);
        } else if (i >= f.fix) {  // já fixou, ainda não pagou
            const T& s = w.S[f.x * nodes_.size() + f.fix];
            if (f.look != kNone) {
                v += P * lookback_known(w, f) * f.a;
                continue;
            }
            if (f.bar != kNone) {
                const T& alive = w.alive[f.bar * nodes_.size() + f.fix];
                v += P * aad::positive_part(T((s - f.strike) * f.w)) * (barriers_[f.bar].in ? T(1.0 - alive) : alive) * f.a;
                continue;
            }
            v += f.kind == FlowKind::Scalar ? P * s * f.a : P * aad::positive_part(T((s - f.strike) * f.w)) * f.a;
        } else if (f.kind == FlowKind::Scalar) {
            v += forward_of(w, f, i) * P * f.a;
        } else {
            const T F = forward_of(w, f, i);
            if (f.look != kNone) {
                if constexpr (std::is_same_v<T, aad::Number>)
                    if (w.tv) {
                        v += lookback_value<T>(w, f, i, P, F, T((f.fwd != kNone ? w.tv->fwd[f.fwd][i] : variance(w.tv->vol.sigma[f.x], f.x, nodes_[i], nodes_[f.fix])) * f.vs), w.tv->vol.sigma[f.x][seg_at_[f.x * nodes_.size() + i]]);
                        continue;
                    }
                v += lookback_value<T>(w, f, i, P, F, T((f.fwd != kNone ? forwards_[f.fwd].var[i] : price_variance(f.x, nodes_[i], nodes_[f.fix])) * f.vs), T(price_sigma(f.x, i)));
                continue;
            }
            if (f.bar != kNone) {
                if constexpr (std::is_same_v<T, aad::Number>)
                    if (w.tv) {
                        v += barrier_value<T>(w, f, i, P, F, T((f.fwd != kNone ? w.tv->fwd[f.fwd][i] : variance(w.tv->vol.sigma[f.x], f.x, nodes_[i], nodes_[f.fix])) * f.vs), w.tv->vol.sigma[f.x][seg_at_[f.x * nodes_.size() + i]], T(variance(w.tv->vol.sigma[f.x], f.x, nodes_[i], nodes_[f.fix]) * f.vs));
                        continue;
                    }
                v += barrier_value<T>(w, f, i, P, F, T((f.fwd != kNone ? forwards_[f.fwd].var[i] : price_variance(f.x, nodes_[i], nodes_[f.fix])) * f.vs), T(price_sigma(f.x, i)), T(price_variance(f.x, nodes_[i], nodes_[f.fix]) * f.vs));
                continue;
            }
            auto black = [&](const auto& sd) {
                const T d1 = aad::log(F / f.strike) / sd + 0.5 * sd;
                v += P * (F * aad::normal_cdf(T(d1 * f.w)) - f.strike * aad::normal_cdf(T((d1 - sd) * f.w))) * (f.a * f.w);
            };
            if constexpr (std::is_same_v<T, aad::Number>) {
                if (w.tv) {
                    black(T(aad::sqrt((f.fwd != kNone ? w.tv->fwd[f.fwd][i] : variance(w.tv->vol.sigma[f.x], f.x, nodes_[i], nodes_[f.fix])) * f.vs)));
                    continue;
                }
            }
            black(std::sqrt((f.fwd != kNone ? forwards_[f.fwd].var[i] : price_variance(f.x, nodes_[i], nodes_[f.fix])) * f.vs));
        }
    }
    for (std::uint32_t j = t.l0; j < t.l1; ++j) {
        const CdiLeg& l = legs_[j];
        if (i < l.begin || i >= l.end) continue;
        v += aad::exp(w.lnB[i] - w.lnB[l.reset[i]]) * l.n[i];
    }
    for (std::uint32_t j = t.r0; j < t.r1; ++j) {
        if (floats_[j].pay <= i) continue;
        FloatFlow shifted;
        const FloatFlow& f = at_node(floats_[j], i, shifted);
        T c(f.b);
        if (f.a != 0.0 && f.opt != kNone) c += caplet_value(w, f, j, i) * f.a;
        else if (f.a != 0.0) c += aad::exp(log_growth(w, j, i)) * f.a;
        c = c * w.df[f.s_pay];
        v += f.x == kNone ? c : T(c * w.S[f.x * nodes_.size() + i]);
    }
    return v;
}

// Adjunto escrito à mão do kernel: soma wt[medida] dV nos vetores G (por curva e nó) e ln S0
inline void GenericEngine::scatter(Work<double>& w, std::size_t k, std::size_t i, const Vec& wt, Grad& A, VegaPath* vp) const {
    const std::size_t N = nodes_.size();
    auto dG = [&](std::size_t c, std::size_t n, double v) {
        Vec& a = A.G[c * N + n];
        for (std::size_t m = 0; m < kMeasures; ++m) a[m] += wt[m] * v;
    };
    auto dlnP = [&](std::uint32_t s, double v) {  // d ln P(t_i,T) = dG(i) - dG(T)
        dG(slots_[s].curve, i, v);
        dG(slots_[s].curve, slots_[s].node, -v);
        if (vp) axpy4(vp->lnP[s], wt, v), vp->bonds[slots_[s].curve] = 1;
    };
    auto dlnB = [&](std::size_t n, double v) {
        dG(num_, n, v);
        if (vp) axpy4(vp->lnB[n], wt, v);
    };
    auto dlnS = [&](std::uint32_t x, std::size_t n, double v) {
        for (std::size_t m = 0; m < kMeasures; ++m) A.X[x][m] += wt[m] * v;
        if (vp) axpy4(vp->lnS[x * N + n], wt, v);
        if (mkt_.scalars[x].drift.rate_differential) {
            dG(dom_[x], n, v);
            dG(for_[x], n, -v);
        }
    };
    auto dlog = [&](std::uint32_t at, double v) {  // v: derivada em ln do valor de logs_[at]
        if (v == 0.0) return;
        if (vp) axpy4(A.conv[logs_[at].begin + i], wt, v);
        for (const auto& l : logs_[at].terms) {
            if (l.index) dlnS(l.x, std::min<std::size_t>(i, l.node), l.c * v);
            if (i < l.node) {
                dlnP(l.slot, l.c * v);
            } else {
                dlnB(i, l.c * v);
                dlnB(l.node, -l.c * v);
            }
        }
    };
    const TradeC& t = trades_[k];
    std::uint32_t& q = w.first[k];
    while (q < t.f1 && flows_[q].pay <= i) ++q;
    for (std::uint32_t j = q; j < t.f1; ++j) {
        Flow shifted;
        const Flow& f = at_node(flows_[j], i, shifted);
        const double P = w.df[f.s_pay];
        if (f.kind == FlowKind::Fixed) {
            dlnP(f.s_pay, P * f.a);
            continue;
        }
        if (f.kind == FlowKind::Credit || f.kind == FlowKind::Cash) {
            const double v = f.a * (f.x != kNone ? w.S[f.x * N + i] : 1.0) * (f.kind == FlowKind::Credit ? P : 1.0) * (i < f.fix ? w.df[f.s_dom] : 1.0);
            if (f.x != kNone) dlnS(f.x, i, v);
            if (f.kind == FlowKind::Credit) dlnP(f.s_pay, v);
            if (i < f.fix) dlnP(f.s_dom, v);
            continue;
        }
        if (f.kind == FlowKind::Log) {
            dlog(f.log, log_value(w, f, i));
            continue;
        }
        auto dcov = [&](std::size_t ch, std::size_t j, double v) {
            if (vp && f.cov != kNone) axpy4(A.conv[covs_[f.cov].begin + covs_[f.cov].at(ch, i, j)], wt, v);
        };
        auto dlag = [&](std::uint32_t id, std::size_t j, double v) {
            if (vp && id != kNone) axpy4(A.conv[covs_[id].begin + covs_[id].at(0, i, j)], wt, v);
        };
        if (f.kind == FlowKind::Ratio) {
            scatter_ratio(w, f, i, vp != nullptr, dlog, dlnP, dlnS, [&](std::size_t x, std::size_t b, double v) { axpy4(A.sig[sig_begin_[x] + b], wt, v); }, dcov);
            continue;
        }
        if (f.kind == FlowKind::Daily) {
            scatter_daily(w, f, i, vp != nullptr, dlnP, dlnS, [&](std::size_t x, std::size_t b, double v) { axpy4(A.sig[sig_begin_[x] + b], wt, v); }, dcov, dlag);
            continue;
        }
        if (f.kind == FlowKind::Asian) {
            scatter_asian(w, f, i, dlnP, dlnS, [&](std::size_t b, double v) { if (vp) axpy4(A.sig[sig_begin_[f.x] + b], wt, v); }, dcov, dlag);
            continue;
        }
        if (f.bar != kNone || f.look != kNone) {
            auto dsig = [&](std::size_t b, double v) { if (vp) axpy4(A.sig[sig_begin_[f.x] + b], wt, v); };
            auto dvar = [&](double v) {  // na variância até o fixing, já com o smile
                                if (!vp) return;
                                if (f.fwd != kNone) { axpy4(A.conv[forwards_[f.fwd].begin + i], wt, v * f.vs); return; }
                                vol_pieces(f.x, nodes_[i], nodes_[f.fix], [&](std::size_t b, double tau) { axpy4(A.sig[sig_begin_[f.x] + b], wt, v * f.vs * 2.0 * sg_[sig_begin_[f.x] + b] * tau); });
            };
            f.bar != kNone ? scatter_barrier(w, f, i, dlnP, dlnS, dlag, dsig, dvar, [&](std::size_t n, double v) { axpy4(A.edge[f.bar * N + n], wt, v); }) : scatter_lookback(w, f, i, dlnP, dlnS, dlag, dsig, dvar);
            continue;
        }
        if (i >= f.fix) {
            const double s = w.S[f.x * N + f.fix];
            if (f.kind == FlowKind::Option && (s - f.strike) * f.w <= 0.0) continue;
            const double wa = f.kind == FlowKind::Option ? f.a * f.w : f.a;
            dlnP(f.s_pay, P * (f.kind == FlowKind::Option ? s - f.strike : s) * wa);
            dlnS(f.x, f.fix, P * s * wa);
            continue;
        }
        const double F = forward_of(w, f, i);
        double v = F * P * f.a, dF = v;  // dF: derivada em ln F
        if (f.kind == FlowKind::Option) {
            const double sd = std::sqrt((f.fwd != kNone ? forwards_[f.fwd].var[i] : variance(f.x, nodes_[i], nodes_[f.fix])) * f.vs);
            const double d1 = std::log(F / f.strike) / sd + 0.5 * sd;
            dF = P * F * aad::normal_cdf(d1 * f.w) * f.a * f.w;
            v = dF - P * f.strike * aad::normal_cdf((d1 - sd) * f.w) * f.a * f.w;
            if (vp && f.fwd != kNone)
                axpy4(A.conv[forwards_[f.fwd].begin + i], wt, P * F * std::exp(-0.5 * d1 * d1) * 0.3989422804014327 * f.vs / (2.0 * sd) * f.a);
            else if (vp)  // vega de Black: a mesma para call e put. d sd / d sigma_b = sigma_b tau_b / sd
                vol_pieces(f.x, nodes_[i], nodes_[f.fix], [&](std::size_t b, double tau) {
                    axpy4(A.sig[sig_begin_[f.x] + b], wt, P * F * std::exp(-0.5 * d1 * d1) * 0.3989422804014327 * (sg_[sig_begin_[f.x] + b] * tau * f.vs / sd) * f.a);
                });
        }
        dlnP(f.s_pay, v);
        dlnS(f.x, i, dF);
        if (f.fx) {
            dlnP(f.s_for, dF);
            dlnP(f.s_dom, -dF);
            dlag(f.lag, 0, -dF);
        }
    }
    for (std::uint32_t j = t.l0; j < t.l1; ++j) {
        const CdiLeg& l = legs_[j];
        if (i < l.begin || i >= l.end) continue;
        const std::uint32_t r = l.reset[i];
        const double v = std::exp(w.lnB[i] - w.lnB[r]) * l.n[i];
        dlnB(i, v);
        dlnB(r, -v);
    }
    for (std::uint32_t j = t.r0; j < t.r1; ++j) {
        if (floats_[j].pay <= i) continue;
        FloatFlow shifted;
        const FloatFlow& f = at_node(floats_[j], i, shifted);
        const double XP = w.df[f.s_pay] * (f.x == kNone ? 1.0 : w.S[f.x * N + i]);
        double A1 = f.a != 0.0 ? XP * f.a * std::exp(log_growth(w, j, i)) : 0.0, v = A1 + XP * f.b;  // A1: derivada em g
        if (f.a != 0.0 && f.opt != kNone) {
            const Caplet& c = caplets_[f.opt];
            const double F = A1 / (XP * f.a), var = c.var[i];
            if (var > kKnownRate) {
                const double sd = std::sqrt(var), d1 = std::log(F / f.strike) / sd + 0.5 * sd;
                const double n1 = f.w * aad::normal_cdf(d1 * f.w), c0 = F * n1 - f.w * f.strike * aad::normal_cdf((d1 - sd) * f.w);
                if (c0 <= 0.0) continue;
                if (vp) axpy4(A.conv[c.begin + i], wt, A1 * std::exp(-0.5 * d1 * d1) * 0.3989422804014327 / (2.0 * sd));
                A1 *= n1, v = XP * f.a * c0;
            } else {
                if ((F - f.strike) * f.w <= 0.0) continue;
                v = (A1 - XP * f.a * f.strike) * f.w, A1 *= f.w;
            }
        }
        dlnP(f.s_pay, v);
        if (f.x != kNone) dlnS(f.x, i, v);
        if (f.a == 0.0) continue;
        if (f.fix != kNone && i > f.fix) {  // ln R = ln P(u,S) - ln P(u,E) = G(E) - G(S)
            dG(f.p, f.pay, A1);
            dG(f.p, f.start, -A1);
            if (vp) axpy4(vp->lnR[j], wt, A1);
            continue;
        }
        dlnP(f.s_end, -A1);
        if (i < f.start) {
            dlnP(f.s_start, A1);
        } else if (f.fix == kNone) {
            dG(f.p, i, A1);
            dG(f.p, f.start, -A1);
            if (vp) axpy4(vp->lnBp[f.proj * N + i], wt, A1), axpy4(vp->lnBp[f.proj * N + f.start], wt, -A1);
        }
    }
}

// O trade k precisa de preço no nó i?
inline bool GenericEngine::needed(std::size_t k, std::size_t i) const {
    const TradeC& t = trades_[k];
    if (t.maturity <= i) return false;
    if (expo_of_node_[i] != kNone) return true;
    if (t.group == kNone) return false;
    const auto& used = groups_[t.group].used_by[i];
    return std::any_of(used.begin(), used.end(), [&](std::uint32_t e) { return t.maturity > expo_[e]; });
}

}  // namespace qf::xa::gmc
