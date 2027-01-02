#pragma once
// MARGEM INICIAL (IM) QUE NÓS POSTAMOS, e o MVA. Teoria e exemplo à mão em docs/conceitos/mva.md
//
//     MVA = sum_e  P(0, t_e) Q_C(t_e) Q_B(t_e)  x  integral no período de IM(t) [ borrow(t_e) - remuneração(t) ] dt
//
// O perfil IM(t) vem pronto e é determinístico: E[D IM] sai das curvas de hoje, sem simular e sem ruído. Em outra moeda,
// E[D X IM] = X(0) P_moeda(0, t) IM(t). A IM é segregada: não entra no FVA, e aqui ainda não reduz o CVA.

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

#include "qf/xasset/gmc/results.hpp"

namespace qf::xa::gmc {

// O que já passou vira o valor de hoje, e degraus iguais se juntam: dois perfis iguais ficam idênticos
inline InitialMargin normalized(const InitialMargin& m) {
    InitialMargin o;
    o.pair = m.pair;
    auto put = [&](double t, double a, double r) {
        if (!o.t.empty() && o.amount.back() == a && o.remuneration.back() == r) return;
        o.t.push_back(t), o.amount.push_back(a), o.remuneration.push_back(r);
    };
    for (std::size_t k = 0; k < m.t.size(); ++k)
        if (k + 1 == m.t.size() || m.t[k + 1] > 0.0) put(std::max(m.t[k], 0.0), m.amount[k], m.remuneration[k]);
    return o;
}
inline bool same_margin(const std::optional<InitialMargin>& a, const std::optional<InitialMargin>& b) {
    return a.has_value() == b.has_value() && (!a || normalized(*a) == normalized(*b));
}
// O perfil `days` dias úteis depois
inline InitialMargin roll_margin(InitialMargin m, int days) {
    for (double& t : m.t) t = std::round((t * kDaysPerYear) - days) / kDaysPerYear;
    return m;
}

inline void validate_margin(const GenericNettingSet& s, const GenericMarket& m) {
    if (!s.margin) return;
    const auto& q = *s.margin;
    auto fail = [&](const std::string& e) { throw std::invalid_argument("Netting set " + s.id + ", margem inicial: " + e); };
    if (q.t.empty() || q.amount.size() != q.t.size() || q.remuneration.size() != q.t.size()) fail("perfil vazio ou com colunas de tamanhos diferentes");
    if (q.t.front() > 0.0) fail("o perfil precisa comecar hoje ou antes");
    for (std::size_t k = 0; k < q.t.size(); ++k) {
        if (k && !(q.t[k] > q.t[k - 1])) fail("datas fora de ordem ou repetidas");
        if (!(q.amount[k] >= 0.0) || !std::isfinite(q.amount[k])) fail("valor negativo ou invalido");
        if (!std::isfinite(q.remuneration[k])) fail("remuneracao invalida");
    }
    if (q.pair.empty()) return;
    const auto& x = m.scalars[m.scalar(q.pair)];
    if (!x.drift.rate_differential || m.commodities.count(q.pair) || x.name == "IPCA" || x.drift.dom != m.numeraire) fail(q.pair + " nao e um cambio contra a moeda do calculo");
    // O salto no default do cliente tem fórmula (margin_profile). O de um terceiro dependeria do default conjunto
    auto third = [](const Extinguisher& e) { return !e.own() && e.fx_jump.on(); };
    if (std::any_of(s.references.begin(), s.references.end(), third) || std::any_of(s.trades.begin(), s.trades.end(), [&](const auto& t) { return t.extinguisher && third(*t.extinguisher); }))
        fail("em moeda estrangeira, nao atende salto do cambio no default de um terceiro");
}

namespace detail {
// Curva que desconta a IM e as que se movem com ela (a base, se for derivada)
inline std::vector<std::size_t> margin_curves(const InitialMargin& q, const GenericMarket& m) {
    const std::size_t c = m.curve(q.pair.empty() ? m.numeraire : m.scalars[m.scalar(q.pair)].drift.foreign);
    return m.curves[c].derived() ? std::vector<std::size_t>{c, m.base_of(c)} : std::vector<std::size_t>{c};
}
inline int margin_day(double t) { return static_cast<int>(std::lround(t * kDaysPerYear)); }
}  // namespace detail

// Por período, a média de E[D IM] e de E[D IM x remuneração]. Com salto do câmbio no default do cliente (`set`), enquanto ele
// vive o câmbio fica exp(-salto x H(t)) abaixo do termo, como nos trades
inline void margin_profile(const InitialMargin& given, const GenericMarket& m, const State& st, const std::vector<double>& t, NettingSetResult& o, const GenericNettingSet* set = nullptr) {
    const InitialMargin q = normalized(given);
    const auto on = detail::margin_curves(q, m);
    const double X = q.pair.empty() ? 1.0 : st.scalar[m.scalar(q.pair)];
    const bool jumps = set && set->fx_jump.on() && !q.pair.empty() && (q.pair == set->fx_jump.scalar || m.scalars[m.scalar(q.pair)].jumps_with == set->fx_jump.scalar);
    for (std::size_t e = 0; e + 1 < t.size(); ++e) {
        double I = jumps ? set->fx_jump.size * set->hazard.integral(t[e]) : 0.0, a = 0.0, b = 0.0;
        for (int d = detail::margin_day(t[e]), j = 0; d > 0; d -= kDaysPerBucket, ++j)
            for (std::size_t c : on) I += st.curve[c][std::min<std::size_t>(static_cast<std::size_t>(j), st.curve[c].size() - 1)] * std::min(d, kDaysPerBucket) / kDaysPerYear;
        for (std::size_t k = 0; k < q.t.size(); ++k) {
            const double lo = std::max(q.t[k], t[e]), hi = k + 1 < q.t.size() ? std::min(q.t[k + 1], t[e + 1]) : t[e + 1];
            if (hi > lo) a += q.amount[k] * (hi - lo), b += q.amount[k] * q.remuneration[k] * (hi - lo);
        }
        const double k = X * std::exp(-I) / (t[e + 1] - t[e]);
        o.im.push_back(k * a), o.im_paid.push_back(k * b);
    }
}
// dMVA/d(curvas, câmbio): o desconto e a conversão. Não inclui o que o mercado faria com a própria margem
inline void margin_gradient(const GenericResult& r, const std::vector<GenericNettingSet>& sets, const GenericMarket& m, const State& st, const XvaWeights& w, State& g) {
    const std::size_t N = sets.size();
    for (std::size_t n = 0; n < N; ++n) {
        if (!sets[n].margin) continue;
        const auto on = detail::margin_curves(*sets[n].margin, m);
        for (std::size_t e = 0; e + 1 < r.t.size(); ++e) {
            const double v = w.im_borrow[e * N + n] * r.sets[n].im[e] - w.im_paid[e * N + n] * r.sets[n].im_paid[e];
            for (int d = detail::margin_day(r.t[e]), j = 0; d > 0; d -= kDaysPerBucket, ++j)
                for (std::size_t c : on) g.curve[c][std::min<std::size_t>(static_cast<std::size_t>(j), g.curve[c].size() - 1)] -= v * std::min(d, kDaysPerBucket) / kDaysPerYear;
            if (!sets[n].margin->pair.empty()) {
                const std::size_t x = m.scalar(sets[n].margin->pair);
                g.scalar[x] += v / st.scalar[x];
            }
        }
    }
}

}  // namespace qf::xa::gmc
