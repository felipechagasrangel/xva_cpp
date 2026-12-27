#pragma once
// Média: compilação, preço e reverso.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "qf/xasset/netting.hpp"
#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

// Situa o dia `d` entre os nós vizinhos e no mês dele, que entra em a.spans se ainda não estava
template <class Want, class SlotOf>
auto GenericEngine::locate_fixing(AsianFlow& a, const ScalarRiskFactors& sc, int d, double weight, Want&& want, SlotOf&& slot) -> typename AsianFlow::Fix {
    AsianFlow::Fix k;
    k.day = d, k.w = weight;
    const auto it = std::lower_bound(nodes_.begin(), nodes_.end(), d);
    k.b = static_cast<std::uint32_t>(it - nodes_.begin()), k.a = *it == d ? k.b : k.b - 1;
    if (k.a != k.b) {
        const double gap = nodes_[k.b] - nodes_[k.a];
        k.u = (d - nodes_[k.a]) / gap, k.var = gap / kDaysPerYear * k.u * (1.0 - k.u);
    }
    // o mês (inicio, fim] que contém o dia; os inícios de mês sempre são nós
    const int m0 = (d - 1) / kDaysPerBucket * kDaysPerBucket;
    const std::uint32_t left = node_of_day_[m0], right = node_of_day_[m0 + kDaysPerBucket];
    if (a.spans.empty() || a.spans.back().left != left) {
        AsianFlow::Span s;
        s.left = left, s.right = right;
        if (sc.drift.rate_differential) {
            const std::size_t dom = mkt_.curve(sc.drift.dom), fgn = mkt_.curve(sc.drift.foreign);
            want(dom, right), want(fgn, right);
            s.r_dom = slot(dom, right), s.r_for = slot(fgn, right);
            if (left > 0) {
                want(dom, left), want(fgn, left);
                s.l_dom = slot(dom, left), s.l_for = slot(fgn, left);
            }
        }
        a.spans.push_back(s);
    }
    k.span = static_cast<std::uint32_t>(a.spans.size() - 1);
    return k;
}

template <class Want, class SlotOf>
void GenericEngine::compile_average(const GenericFlow& f, const std::string& id, Flow& o, Want&& want, SlotOf&& slot, bool store) {
    auto bad = [&](const char* m) { return std::invalid_argument("Trade " + id + ": media " + m); };
    if (f.scalar.empty()) throw bad("sem ativo");
    const bool fl = f.floating_strike;
    if (f.t_reset || f.reset_fixing || (!fl && (f.t_fix || f.fixing))) throw bad("so combina com t_fix no strike flutuante, e nunca com reset");
    if (fl && (!f.option || f.strike != 0.0)) throw bad("com strike flutuante e so para opcao, com strike = 0");
    const std::size_t x = mkt_.scalar(f.scalar);
    const auto& sc = mkt_.scalars[x];
    if (f.option && !(sc.vol > 0.0 && (fl || f.strike > 0.0))) throw std::invalid_argument("Trade " + id + ": opcao pede vol > 0 e strike > 0");
    AsianFlow a;
    int before = std::numeric_limits<int>::min();
    const int pay = to_day(f.t_pay, id);
    auto locate = [&](int d, double weight) { return locate_fixing(a, sc, d, weight, want, slot); };
    for (const auto& q : f.average) {
        const int d = to_day(q.t, id);
        if (d <= before || d > pay) throw bad("fora de ordem ou depois do pagamento");
        if (!(q.weight > 0.0)) throw bad("com peso <= 0");
        if (q.value.has_value() != (d <= 0)) throw bad(d <= 0 ? "com fixing passado sem valor" : "com valor para um dia futuro");
        before = d;
        if (d <= 0) {
            a.known += q.weight * *q.value;
            continue;
        }
        a.fix.push_back(locate(d, q.weight));
    }
    if (fl) {
        const int d = to_day(f.t_fix.value_or(f.t_pay), id);
        if (d < before || d > pay) throw bad("precisa terminar ate t_fix, e t_fix ate o pagamento");
        if (d <= 0) {
            if (!f.fixing) throw std::invalid_argument("Trade " + id + ": fixing passado sem valor");
            o.a *= std::max((f.call ? 1.0 : -1.0) * (*f.fixing - a.known), 0.0);
            return;
        }
        a.floating = true, a.last = locate(d, 1.0);
    } else if (a.fix.empty()) {  // média completa: fluxo fixo
        o.a *= f.option ? std::max((f.call ? 1.0 : -1.0) * (a.known - f.strike), 0.0) : a.known;
        return;
    }
    o.kind = FlowKind::Asian, o.option = f.option;
    o.x = static_cast<std::uint32_t>(x);
    o.strike = f.strike, o.w = f.call ? 1.0 : -1.0;
    o.mu = sc.drift.mu, o.fx = sc.drift.rate_differential;
    if (!store) return;
    o.asian = static_cast<std::uint32_t>(asians_.size());
    if (f.option)
        for (int d = 0; d <= (fl ? a.last.day : a.fix.back().day); ++d) a.growth.push_back(std::expm1(o.vs * price_variance(x, 0, d)));
    o.lag = lag_of(o.x, a.fix, fl ? std::optional<int>(a.last.day) : std::nullopt, pay);
    if (f.option) o.cov = cov_of(FlowKind::Asian, {o.x}, a.fix, fl ? a.last.day : 0);
    asians_.push_back(std::move(a));
}

template <class T>
auto GenericEngine::span_line(const Work<T>& w, const Flow& f, const typename AsianFlow::Span& s, std::size_t i, const T& lnS) const -> SpanLine<T> {
    auto ln_forward = [&](std::uint32_t node, std::uint32_t dom, std::uint32_t fgn) -> T {
        if (!f.fx) return lnS + f.mu * (node_time(node) - node_time(i));
        return lnS + aad::log(w.df[fgn]) - aad::log(w.df[dom]);
    };
    const bool inside = s.left <= i;
    SpanLine<T> o{inside ? lnS : ln_forward(s.left, s.l_dom, s.l_for), T(0.0), inside ? nodes_[i] : nodes_[s.left]};
    o.slope = (ln_forward(s.right, s.r_dom, s.r_for) - o.lnL) / double(nodes_[s.right] - o.day0);
    return o;
}

inline double GenericEngine::growth_at(const AsianFlow& a, std::size_t x, int now, int day) const {
    if (flat_price_vol(x)) return a.growth[static_cast<std::size_t>(day - now)];
    const double g0 = a.growth[static_cast<std::size_t>(now)];
    return (a.growth[static_cast<std::size_t>(day)] - g0) / (1.0 + g0);
}

inline double GenericEngine::rate_growth(const Flow& f, std::size_t i, std::size_t j, std::size_t ch, double g) const {  // soma os juros a e^{var} - 1
    if (f.cov == kNone) return g;
    const RateCov& q = covs_[f.cov];
    const std::size_t at = q.at(ch, i, j);
    return (1.0 + g) * (f.vs == 1.0 ? q.boost[at] : std::exp(f.vs * q.var[at])) - 1.0;
}

// Valor da média ou da opção sobre ela em t_i. `var(d0, d1)`: variância entre dois dias, em double ou na fita com vega
template <class T, class Var>
T GenericEngine::asian_value(Work<T>& w, const Flow& f, std::size_t i, Var&& var_of, const std::vector<std::decay_t<decltype(std::declval<Var>()(0, 1))>>* rates) const {
    using V = decltype(var_of(0, 1));
    const AsianFlow& a = asians_[f.asian];
    const T* S = &w.S[f.x * nodes_.size()];
    const T& P = w.df[f.s_pay];
    const int now = nodes_[i];
    T R(a.known * f.known);
    std::size_t j0 = 0;
    auto past = [&](const typename AsianFlow::Fix& q) -> T {
        if (q.a == q.b) return S[q.a] * q.w;
        const V bridge = [&]() -> V {  // o passado do caminho: a vol que o simulou
            if constexpr (std::is_same_v<V, double>) return variance(f.x, nodes_[q.a], nodes_[q.b]);
            else return var_of(nodes_[q.a], nodes_[q.b]);
        }();
        return aad::exp(aad::log(S[q.a]) * (1.0 - q.u) + aad::log(S[q.b]) * q.u + bridge * (0.5 * q.u * (1.0 - q.u))) * q.w;
    };
    for (; j0 < a.fix.size() && a.fix[j0].day <= now; ++j0) R += past(a.fix[j0]);
    const std::size_t n = a.fix.size();
    if (a.floating && a.last.day <= now) return P * aad::positive_part(T((past(a.last) - R) * f.w)) * f.a;
    if (!a.floating && j0 == n) return f.option ? T(P * aad::positive_part(T((R - f.strike) * f.w)) * f.a) : T(P * R * f.a);
    const T lnS = aad::log(S[i]);
    w.avg.resize(n);
    T M(0.0);
    SpanLine<T> line{};
    for (std::size_t j = j0; j < n; ++j) {
        const auto& q = a.fix[j];
        if (j == j0 || q.span != a.fix[j - 1].span) line = span_line(w, f, a.spans[q.span], i, lnS);
        w.avg[j] = aad::exp(line.lnL + line.slope * double(q.day - line.day0)) * q.w;
        if (f.lag != kNone) w.avg[j] *= lag_factor(w, f.lag, i, j);
        M += w.avg[j];
    }
    if (!f.option) return P * (R + M) * f.a;
    auto growth = [&](std::size_t j, std::size_t ch) {  // e^{variância até o fixing j} - 1. Canal 1: covariância com o câmbio do strike
        const int day = a.fix[j].day;
        if constexpr (std::is_same_v<V, double>) return rate_growth(f, i, j, ch, growth_at(a, f.x, now, day));
        else return T(aad::exp((rates ? V(var_of(now, day) + (*rates)[covs_[f.cov].at(ch, i, j)]) : var_of(now, day)) * f.vs) - 1.0);
    };
    T Q(0.0), tail(0.0), C(0.0);  // Var(média que falta) = sum_jk p_j p_k (e^{sigma^2 min(t_j,t_k)} - 1)
    if (f.option)
        for (std::size_t j = n; j-- > j0;) {
            Q += w.avg[j] * (w.avg[j] + 2.0 * tail) * growth(j, 0);
            if (a.floating) C += w.avg[j] * growth(j, 1);  // Cov(S, média) / F
            tail += w.avg[j];
        }
    if (a.floating) {
        line = span_line(w, f, a.spans[a.last.span], i, lnS);
        T F = aad::exp(line.lnL + line.slope * double(a.last.day - line.day0));
        if (f.lag != kNone) F *= lag_factor(w, f.lag, i, n);
        const T B = R + M;
        const T var(rates ? V(var_of(now, a.last.day) + (*rates)[covs_[f.cov].at(2, i, 0)]) : var_of(now, a.last.day));
        const T v2 = var + aad::log(T(1.0 + Q / (B * B))) - 2.0 * aad::log(T(1.0 + C / B));
        if (value_of(v2) <= kNoVar * value_of(var)) return P * aad::positive_part(T((F - B) * f.w)) * f.a;
        const T sd = aad::sqrt(v2), d1 = aad::log(T(F / B)) / sd + 0.5 * sd;
        return P * (F * aad::normal_cdf(T(d1 * f.w)) - B * aad::normal_cdf(T((d1 - sd) * f.w))) * (f.a * f.w);
    }
    const T K = f.strike - R;
    if (value_of(K) <= 0.0) return f.w > 0.0 ? T(P * (M - K) * f.a) : T(0.0);  // o que fixou já passou do strike
    const T sd = aad::sqrt(T(aad::log(T(1.0 + Q / (M * M)))));
    const T d1 = aad::log(T(M / K)) / sd + 0.5 * sd;
    return P * (M * aad::normal_cdf(T(d1 * f.w)) - K * aad::normal_cdf(T((d1 - sd) * f.w))) * (f.a * f.w);
}

// Reverso de asian_value: derivadas em ln P, ln S de cada nó e vol do ativo por faixa, dvol(faixa, valor)
// dcov(canal, fixing, valor) e dlag(tabela, fixing, valor)
template <class DlnP, class DlnS, class Dvol, class Dcov, class Dlag>
void GenericEngine::scatter_asian(Work<double>& w, const Flow& f, std::size_t i, DlnP&& dlnP, DlnS&& dlnS, Dvol&& dvol, Dcov&& dcov, Dlag&& dlag) const {
    const AsianFlow& a = asians_[f.asian];
    const double* S = &w.S[f.x * nodes_.size()];
    const double c = w.df[f.s_pay] * f.a;
    const int now = nodes_[i];
    const std::size_t n = a.fix.size();
    auto past = [&](const AsianFlow::Fix& q) {
        return q.w * (q.a == q.b ? S[q.a] : std::exp((1.0 - q.u) * std::log(S[q.a]) + q.u * std::log(S[q.b]) + 0.5 * step_sigma(f.x, q.a) * step_sigma(f.x, q.a) * q.var));
    };
    double R = a.known * f.known, M = 0.0;
    std::size_t j0 = 0;
    for (; j0 < n && a.fix[j0].day <= now; ++j0) R += past(a.fix[j0]);
    const double lnS = std::log(S[i]);
    w.avg.resize(n);
    SpanLine<double> line{};
    for (std::size_t j = j0; j < n; ++j) {
        const auto& q = a.fix[j];
        if (j == j0 || q.span != a.fix[j - 1].span) line = span_line(w, f, a.spans[q.span], i, lnS);
        M += w.avg[j] = q.w * std::exp(line.lnL + line.slope * (q.day - line.day0)) * (f.lag == kNone ? 1.0 : lag_factor(w, f.lag, i, j));
    }
    // V = c * g(R, p_j);  dR = dV/dR;  dM e dQ: por M e pela variância, com p_j na soma
    double V = c * (R + M), dR = c, dM = c, dQ = 0.0, dC = 0.0;
    double Q = 0.0, C = 0.0;
    const double* sg = &sg_[sig_begin_[f.x]];
    const std::size_t steps = mkt_.scalars[f.x].vol_steps();
    w.dvar.assign(2 * steps, 0.0);  // [faixa]: derivadas de Q e, depois, de C na vol da faixa
    double *Qs = w.dvar.data(), *Cs = Qs + steps;
    if (f.option) {
        double sum = 0.0;
        for (std::size_t j = n; j-- > j0;) {
            const double g0 = growth_at(a, f.x, now, a.fix[j].day), g = rate_growth(f, i, j, 0, g0), pp = w.avg[j] * (w.avg[j] + 2.0 * sum);
            const double gl = a.floating ? rate_growth(f, i, j, 1, g0) : 0.0;
            Q += pp * g;
            if (a.floating) C += w.avg[j] * gl;
            vol_pieces(f.x, now, a.fix[j].day, [&](std::size_t b, double tau) {
                const double dv = 2.0 * sg[b] * tau * f.vs;
                Qs[b] += pp * (g + 1.0) * dv;
                if (a.floating) Cs[b] += w.avg[j] * (gl + 1.0) * dv;
            });
            sum += w.avg[j];
        }
    }
    auto to_past = [&](const AsianFlow::Fix& q, double e) {  // e = dV/d ln(fixing)
        dlnS(f.x, q.a, (1.0 - q.u) * e);
        if (q.a == q.b) return;
        dlnS(f.x, q.b, q.u * e);
        dvol(seg_at_[f.x * nodes_.size() + q.a], e * q.var * step_sigma(f.x, q.a));
    };
    auto weight = [&](const AsianFlow::Fix& q) {  // peso do fim do mês no ln do forward
        const int day0 = std::max(now, nodes_[a.spans[q.span].left]);
        return double(q.day - day0) / (nodes_[a.spans[q.span].right] - day0);
    };
    auto to_span = [&](const AsianFlow::Span& s, double gl, double gr) {
        if (!f.fx) return;
        if (s.left > i) dlnP(s.l_for, gl), dlnP(s.l_dom, -gl);
        dlnP(s.r_for, gr), dlnP(s.r_dom, -gr);
    };
    double all = 0.0;  // peso total em ln S(t_i)
    if (a.floating) {
        const auto& q = a.last;
        const bool known = q.day <= now;
        double F, B = R + M, dF;
        if (known) {
            F = past(q);
        } else {
            line = span_line(w, f, a.spans[q.span], i, lnS);
            F = std::exp(line.lnL + line.slope * (q.day - line.day0)) * (f.lag == kNone ? 1.0 : lag_factor(w, f.lag, i, n));
        }
        const double var = known ? 0.0 : variance(f.x, now, q.day) + (f.cov == kNone ? 0.0 : covs_[f.cov].var[covs_[f.cov].at(2, i, 0)]), k = Q / (B * B), h = C / B;
        const double v2 = known ? 0.0 : var + std::log1p(k) - 2.0 * std::log1p(h);
        if (known || v2 <= kNoVar * var) {
            V = c * f.w * (F - B);
            if (V * c <= 0.0) return;
            dF = c * f.w * F, dR = dM = -c * f.w;
        } else {
            const double sd = std::sqrt(v2), d1 = std::log(F / B) / sd + 0.5 * sd;
            const double N1 = aad::normal_cdf(d1 * f.w), N2 = aad::normal_cdf((d1 - sd) * f.w);
            const double D = c * F * std::exp(-0.5 * d1 * d1) * 0.3989422804014327 / (2.0 * sd);  // dV / d v2
            V = c * f.w * (F * N1 - B * N2), dF = c * f.w * F * N1;
            dQ = D / (B * B * (1.0 + k)), dC = -2.0 * D / (B * (1.0 + h));
            dR = dM = -c * f.w * N2 - 2.0 * dQ * k * B - dC * h;
            for (std::size_t b = 0; b < steps; ++b) dvol(b, dQ * Qs[b] + dC * Cs[b]);
            vol_pieces(f.x, now, q.day, [&](std::size_t b, double tau) { dvol(b, D * 2.0 * sg[b] * tau); });
            dcov(2, 0, D);
        }
        if (known) {
            to_past(q, dF);
        } else {
            const double y = weight(q);
            to_span(a.spans[q.span], (1.0 - y) * dF, y * dF);
            dlag(f.lag, n, -dF);
            all += dF;
        }
    } else if (f.option) {
        const double K = f.strike - R;
        if (j0 == n || K <= 0.0) {
            const double pay = f.w * (R + M - f.strike);
            if (pay <= 0.0 || (j0 < n && f.w < 0.0)) return;
            V = c * pay, dR = dM = c * f.w;
        } else {
            const double q = Q / (M * M), sd = std::sqrt(std::log1p(q)), d1 = std::log(M / K) / sd + 0.5 * sd;
            const double N1 = aad::normal_cdf(d1 * f.w), N2 = aad::normal_cdf((d1 - sd) * f.w);
            const double dsd = c * M * std::exp(-0.5 * d1 * d1) * 0.3989422804014327;  // igual para call e put
            V = c * f.w * (M * N1 - K * N2), dR = c * f.w * N2;
            dQ = dsd / (2.0 * sd * (1.0 + q) * M * M);  // d sd / d Q
            dM = c * f.w * N1 - 2.0 * dQ * q * M;
            for (std::size_t b = 0; b < steps; ++b) dvol(b, dQ * Qs[b]);
        }
    }
    dlnP(f.s_pay, V);
    for (std::size_t j = 0; j < j0; ++j) to_past(a.fix[j], dR * past(a.fix[j]));
    double tail = M, head = 0.0, gl = 0.0, gr = 0.0;
    for (std::size_t j = j0; j < n; ++j) {
        const auto& q = a.fix[j];
        const double p = w.avg[j], g0 = dQ != 0.0 ? growth_at(a, f.x, now, q.day) : 0.0, g = dQ != 0.0 ? rate_growth(f, i, j, 0, g0) : 0.0;
        const double gc = dC != 0.0 ? rate_growth(f, i, j, 1, g0) : 0.0;
        const double e = p * (dM + 2.0 * dQ * (g * tail + head) + dC * gc);  // tail: p_j e os seguintes; head: sum g_k p_k antes
        tail -= p, head += g * p, all += e;
        dlag(f.lag, j, -e);
        if (dQ != 0.0) dcov(0, j, dQ * p * (p + 2.0 * tail) * (g + 1.0) * f.vs);
        if (dC != 0.0) dcov(1, j, dC * p * (gc + 1.0) * f.vs);
        const double y = weight(q);
        gl += (1.0 - y) * e, gr += y * e;
        if (j + 1 < n && a.fix[j + 1].span == q.span) continue;
        to_span(a.spans[q.span], gl, gr);
        gl = gr = 0.0;
    }
    if (all != 0.0) dlnS(f.x, i, all);
}

}  // namespace qf::xa::gmc
