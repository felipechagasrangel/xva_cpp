#pragma once
// =============================================================================
//  Lookback: preço dado o cenário e o extremo já observado (docs/conceitos/lookback.md)
// =============================================================================
//  Toda lookback sai de uma conta só. Com s = 1 (máximo) ou -1 (mínimo), m' o extremo de agora até T e L o extremo já visto:
//      G(L) = E[ ( s (m' - L) )^+ ]        L do lado de fora do câmbio de agora
//      strike fixo      s (L - K) + G(L)    com L = o mais extremo entre o já visto e K
//      strike flutuante s (L - F) + G(L)
//  Goldman-Sosin-Gatto / Conze-Viswanathan, com g = ln(F/S), sem desconto:
//      G = s [ F N(s d1) - L N(s d2) ] + s S (v / 2g) [ e^g N(s d1) - (L/S)^{2g/v} N(s (d1 - 2g/sd)) ]

#include <cmath>

#include "qf/xasset/barrier_formula.hpp"

namespace qf::xa::gmc::lookback {

template <class T>
T beyond(const T& lnS, const T& lnF, const T& lnL, const T& v, double s) {
    using aad::exp, aad::sqrt, aad::normal_cdf;
    using barrier::num;
    const T sd = sqrt(v), g = lnF - lnS, b = lnL - lnS, half = v * T(0.5), S = exp(lnS);
    const T d1 = (g - b + half) / sd, u = g / sd, c = b * T(2.0) / v;
    const T n1 = normal_cdf(T(d1 * T(s)));
    const T black = exp(lnF) * n1 - exp(lnL) * normal_cdf(T((d1 - sd) * T(s)));
    T r(0.0);  // [ e^g N(..) - e^{c g} N(..) ] / g
    const T n2 = normal_cdf(T((d1 - u * T(2.0)) * T(s)));
    if (std::fabs(num(u)) > 3e-3) {
        r = (exp(g) * n1 - exp(T(c * g)) * n2) / g;
    } else {  // juros iguais: 0/0. Série em g
        const T z = (half - b) / sd, cg = c * g, dens = exp(T(z * z * T(-0.5))) * T(0.3989422804014327 * 2.0 * s) / sd;
        r = (T(1.0) + g * T(0.5) + g * g * T(1.0 / 6.0)) * n1 - c * (T(1.0) + cg * T(0.5) + cg * cg * T(1.0 / 6.0)) * n2 + dens * (T(1.0) + (z * z - T(1.0)) * u * u * T(1.0 / 6.0));
    }
    return (black + S * half * r) * T(s);
}

}  // namespace qf::xa::gmc::lookback
