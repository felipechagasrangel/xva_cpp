#pragma once
// =============================================================================
//  Barreira: preço por reflexão, dado o cenário (docs/conceitos/barreiras.md)
// =============================================================================
//  X = ln S(T) - ln S(t) ~ N(m, v), com m = ln(F/S) - v/2, e o caminho entre os dois é um browniano com drift de mesma razão
//  m/v o tempo todo. Refletindo o caminho na barreira b = ln(H/S):
//      E[ g(X), sem tocar ] = E[ g(X) 1{vivo} ] - e^{2 m b / v} E[ g(2b + X) 1{vivo} ]
//  Os dois termos são Black truncado em H; o segundo é o primeiro com S e F multiplicados por (H/S)^2.
//  Escrito em T, serve em double, na fita e em Dual (as quatro derivadas de uma vez, sem fita).

#include <array>
#include <cmath>
#include <limits>

#include "aad/number.hpp"

namespace qf::xa::gmc::barrier {

// Valor e derivadas em N entradas. Barreira e lookback: (ln S, ln F, ln H, v)
template <std::size_t N>
struct DualN {
    double v = 0.0;
    std::array<double, N> d{};
    DualN() = default;
    DualN(double x) : v(x) {}
    static DualN input(double x, std::size_t k) {
        DualN o(x);
        o.d[k] = 1.0;
        return o;
    }
};
using Dual = DualN<4>;
template <std::size_t N>
DualN<N> chain(double v, const DualN<N>& a, double da) {
    DualN<N> o(v);
    for (std::size_t k = 0; k < N; ++k) o.d[k] = da * a.d[k];
    return o;
}
template <std::size_t N>
DualN<N> chain(double v, const DualN<N>& a, double da, const DualN<N>& b, double db) {
    DualN<N> o(v);
    for (std::size_t k = 0; k < N; ++k) o.d[k] = da * a.d[k] + db * b.d[k];
    return o;
}
template <std::size_t N> DualN<N> operator+(const DualN<N>& a, const DualN<N>& b) { return chain(a.v + b.v, a, 1.0, b, 1.0); }
template <std::size_t N> DualN<N> operator-(const DualN<N>& a, const DualN<N>& b) { return chain(a.v - b.v, a, 1.0, b, -1.0); }
template <std::size_t N> DualN<N> operator*(const DualN<N>& a, const DualN<N>& b) { return chain(a.v * b.v, a, b.v, b, a.v); }
template <std::size_t N> DualN<N> operator/(const DualN<N>& a, const DualN<N>& b) { return chain(a.v / b.v, a, 1.0 / b.v, b, -a.v / (b.v * b.v)); }
template <std::size_t N> DualN<N> exp(const DualN<N>& a) { const double e = std::exp(a.v); return chain(e, a, e); }
template <std::size_t N> DualN<N> sqrt(const DualN<N>& a) { const double s = std::sqrt(a.v); return chain(s, a, 0.5 / s); }
template <std::size_t N> DualN<N> normal_cdf(const DualN<N>& a) { return chain(aad::normal_cdf(a.v), a, 0.3989422804014327 * std::exp(-0.5 * a.v * a.v)); }
inline double num(double x) { return x; }
inline double num(const aad::Number& x) { return x.value(); }
template <std::size_t N> double num(const DualN<N>& x) { return x.v; }

// Distância de Broadie-Glasserman-Kou: com fixing diário, a barreira contínua equivalente fica mais longe
//     ln H' = ln H +- 0,5826 sigma sqrt(1/252)
inline constexpr double kDailyShift = 0.5825971579390107 / 15.874507866387544;

// E[ (w (S_T - K))^+ , sem tocar H até T ], sem desconto. Zero se S já está do outro lado
template <class T>
T alive_payoff(const T& lnS, const T& lnF, const T& lnH, const T& v, double K, double w, bool up) {
    using aad::exp, aad::sqrt, aad::normal_cdf;
    if (up ? num(lnS) >= num(lnH) : num(lnS) <= num(lnH)) return T(0.0);
    const double lnK = std::log(K);
    // onde a opção paga e está viva: (lo, hi), em ln S_T. Um extremo é K ou H, o outro é H ou infinito
    const bool strike_low = w > 0.0, h = num(lnH) > lnK;
    if (strike_low && up && !h) return T(0.0);
    if (!strike_low && !up && h) return T(0.0);
    const bool has_lo = strike_low || !up, has_hi = !strike_low || up;
    const T k(lnK);
    const T lo = strike_low ? (up ? k : (h ? lnH : k)) : lnH, hi = strike_low ? lnH : (up ? (h ? k : lnH) : k);
    const T sd = sqrt(v), half = v * T(0.5);
    auto black = [&](const T& f) {  // w E[ (S_T - K) 1{lo < ln S_T < hi} ]
        T n1(0.0), n2(0.0);
        if (has_lo) {
            const T d = (f - lo + half) / sd;
            n1 = normal_cdf(d), n2 = normal_cdf(T(d - sd));
            if (has_hi) { const T e = (f - hi + half) / sd; n1 = n1 - normal_cdf(e), n2 = n2 - normal_cdf(T(e - sd)); }
        } else {
            const T e = (hi - f - half) / sd;  // tudo abaixo de hi
            n1 = normal_cdf(e), n2 = normal_cdf(T(e + sd));
        }
        return T((exp(f) * n1 - T(K) * n2) * T(w));
    };
    const T b = lnH - lnS;
    return black(lnF) - exp(T((lnF - lnS - half) * b * T(2.0) / v)) * black(T(lnF + b * T(2.0)));
}
// Probabilidade de não tocar até T
inline double no_touch(double lnS, double lnF, double lnH, double v, bool up) {
    const double s = up ? 1.0 : -1.0, b = s * (lnH - lnS), m = s * (lnF - lnS - 0.5 * v), sd = std::sqrt(v);
    return b <= 0.0 ? 0.0 : aad::normal_cdf((b - m) / sd) - std::exp(2.0 * m * b / v) * aad::normal_cdf((-b - m) / sd);
}

}  // namespace qf::xa::gmc::barrier
