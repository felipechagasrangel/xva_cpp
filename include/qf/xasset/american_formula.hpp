#pragma once
// =============================================================================
//  Americana de câmbio: preço dado o cenário (docs/conceitos/americana.md)
// =============================================================================
//  Ju-Zhong (1999), a correção de segunda ordem de Barone-Adesi-Whaley. Com B a fronteira de exercício e w = +1 call, -1 put:
//      já passou de B     w (S - K)
//      antes de B         europeia(S) + [ w (B - K) - europeia(B) ] (S/B)^lambda / (1 - chi)
//  O prazo e as taxas só aparecem juntos: R = -ln P (juro local até o vencimento), g = ln(F/S) e v (a variância). Logo a
//  curva do cenário entra inteira, pelo juro médio, sem perguntar o prazo.
//  Duas variâncias. Quem exerce cedo olha o câmbio à vista: a fórmula usa `v`, só do câmbio. O que chega ao vencimento é europeia,
//  que leva também a vol dos juros (`vf`). Entra a diferença entre as duas europeias, pesada pela parte do valor que vem do
//  vencimento e pela distância até a fronteira:   (europeia / americana) (1 - (S/B)^lambda)
//  Sem chance de exercício o peso é 1, e a americana é a europeia exata.
//  Escrito em T, como barrier_formula.hpp. A fronteira resolve uma equação; em T, um passo de Newton a partir da raiz já
//  achada em double devolve a mesma raiz e carrega as derivadas dela.

#include <algorithm>
#include <cmath>

#include "qf/xasset/barrier_formula.hpp"

namespace qf::xa::gmc::american {

// Sem juro local a put não se antecipa; sem juro estrangeiro, a call. Aí a americana é a europeia
inline constexpr double kNoCarry = 1e-6;
inline bool early(double R, double g, double w) { return R > kNoCarry && (w < 0.0 || R - g > kNoCarry); }

// ln da fronteira B(g, P, v), com R = -ln P. Só vale se early()
inline double boundary(double g, double P, double v, double K, double w) {
    const double R = -std::log(P), Q = R - g, sd = std::sqrt(v), a = 2.0 * R / v, b = 2.0 * g / v, Dq = P * std::exp(g);
    auto lambda = [&](double h) { return 0.5 * (1.0 - b + w * std::sqrt((b - 1.0) * (b - 1.0) + 4.0 * a / h)); };
    const double l = lambda(1.0 - P);
    double slope = 0.0;
    auto G = [&](double B) {  // valor casado e tangente ao payoff
        const double d = (std::log(B / K) + g) / sd + 0.5 * sd, N = Dq * aad::normal_cdf(w * d);
        slope = w - w * N - w * (1.0 - N) / l + Dq * 0.3989422804014327 * std::exp(-0.5 * d * d) / (sd * l);
        return w * (B - K) - w * (B * N - P * K * aad::normal_cdf(w * (d - sd))) - w * (1.0 - N) * B / l;
    };
    // palpite inicial, entre as fronteiras de prazo infinito e do vencimento (`near` e `far` são macros do windows.h)
    const double perpetual = K / (1.0 - 1.0 / lambda(1.0)), last = w < 0.0 ? K * std::min(1.0, Q > 0.0 ? R / Q : 1.0) : K * std::max(1.0, R / Q);
    double lo = w < 0.0 ? 0.0 : K, hi = w < 0.0 ? K : 1e6 * K;
    double B = perpetual + (last - perpetual) * std::exp(std::max(-50.0, (w < 0.0 ? g - 2.0 * sd : -g - 2.0 * sd) * K / std::fabs(K - perpetual)));
    if (!(B > lo && B < hi)) B = w < 0.0 ? 0.5 * K : 2.0 * K;
    for (int k = 0; k < 60; ++k) {
        const double y = G(B);
        (y * w < 0.0 ? lo : hi) = B;
        double next = B - y / slope;
        if (!(next > lo && next < hi)) next = lo > 0.0 ? std::sqrt(lo * hi) : 0.5 * hi;
        const bool done = std::fabs(next - B) < 1e-10 * K;
        B = next;
        if (done) break;
    }
    return std::log(B);
}

// O mesmo em T, com as derivadas em (g, ln P, v)
template <class T>
T boundary_of(const T& g, const T& lnP, const T& v, double K, double w) {
    using aad::exp, aad::sqrt, aad::normal_cdf;
    using barrier::num;
    const double x0 = boundary(num(g), std::exp(num(lnP)), num(v), K, w);
    const T P = exp(lnP), sd = sqrt(v), a = lnP * T(-2.0) / v, b1 = g * T(2.0) / v - T(1.0), l = (sqrt(T(b1 * b1 + a * T(4.0) / (T(1.0) - P))) * T(w) - b1) * T(0.5);
    const T B0(std::exp(x0)), d = (T(x0 - std::log(K)) + g) / sd + sd * T(0.5), Dq = exp(T(lnP + g));
    const T N = Dq * normal_cdf(T(d * T(w))), n = exp(T(d * d * T(-0.5))) * T(0.3989422804014327);
    const T gap = (B0 - T(K)) * T(w) - (B0 * N - P * T(K) * normal_cdf(T((d - sd) * T(w)))) * T(w) - (T(1.0) - N) * B0 * T(w) / l;
    const T slope = T(w) - N * T(w) - (T(1.0) - N) * T(w) / l + Dq * n / (sd * l);
    return T(x0) - gap / (slope * B0);
}
// No vencimento: K, ou o câmbio em que os juros dos dois lados se pagam, K R / Q
template <class T>
T boundary_end(const T& g, const T& lnP, double K, double w) {
    using barrier::num;
    const T R = T(0.0) - lnP, Q = R - g;
    const double r = num(Q) > 0.0 ? num(R) / num(Q) : 0.0;
    return r > 0.0 && w * std::log(r) > 0.0 ? T(std::log(K * r) - 1.0) + R / Q / T(r) : T(std::log(K));
}

// Valor até o fixing, descontado por P. lnP: do fixing. v: variância do câmbio; vf: a do forward, com os juros
template <class T>
T value(const T& lnS, const T& lnF, const T& lnP, const T& v, const T& vf, double K, double w) {
    using aad::exp, aad::sqrt, aad::normal_cdf;
    using barrier::num;
    const T g = lnF - lnS, R = T(0.0) - lnP, P = exp(lnP), sd = sqrt(v);
    const double lnK = std::log(K);
    auto cdf = [&](const T& d) { return normal_cdf(T(d * T(w))); };
    const T Dq = exp(T(lnP + g));
    auto d1 = [&](const T& x) { return T((x + g - T(lnK)) / sd + sd * T(0.5)); };
    const T S = exp(lnS);
    auto european = [&](const T& root) {
        const T d = (lnF - T(lnK)) / root + root * T(0.5);
        return T((S * Dq * cdf(d) - P * T(K) * cdf(T(d - root))) * T(w));
    };
    if (!early(num(R), num(g), w)) return european(T(sqrt(vf)));
    const T lnB = boundary_of<T>(g, lnP, v, K, w);
    if (w * (num(lnS) - num(lnB)) >= 0.0) return (S - T(K)) * T(w);

    const T a = R * T(2.0) / v, b1 = g * T(2.0) / v - T(1.0), h = T(1.0) - P, rt = sqrt(T(b1 * b1 + a * T(4.0) / h)), l = (rt * T(w) - b1) * T(0.5);
    const T B = exp(lnB), e = d1(lnB), n = exp(T(e * e * T(-0.5))) * T(0.3989422804014327), N1 = cdf(e), N2 = cdf(T(e - sd)), up = exp(g);
    const T A = (B - T(K)) * T(w) - (B * Dq * N1 - P * T(K) * N2) * T(w);
    const T slip = T(0.0) - a * a * T(w) / (h * h * rt);  // alfa x lambda'(h)
    const T den = l * T(2.0) + b1;
    const T aVh = (B * n * sd * up * T(0.5) - (R - g) * B * N1 * up * T(w) + R * T(K) * N2 * T(w)) * T(2.0) / v;  // alfa x d europeia / dh
    const T bb = P * slip / (den * T(2.0)), c = T(0.0) - P / den * (aVh / A + a / h + slip / den);
    const T y = lnS - lnB, chi = (bb * y + c) * y;
    const T euro = european(sd), reach = exp(T(l * y)), all = euro + A * reach / (T(1.0) - chi);
    return all + (european(T(sqrt(vf))) - euro) * euro / all * (T(1.0) - reach);
}

}  // namespace qf::xa::gmc::american
