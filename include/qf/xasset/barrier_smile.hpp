#pragma once
// =============================================================================
//  Barreira (vanna-volga) e lookback (escada de toques) com smile (docs/conceitos/barreiras.md e lookback.md)
// =============================================================================
//  O preço da barreira depende da vol em volta do strike E em volta da barreira. Uma vol só não descreve as duas.
//  Vanna-volga: com a vol no dinheiro, monta-se a carteira de três calls (delta 25, dinheiro, delta 75) que tem o mesmo vega,
//  vanna e volga da barreira. O que essa carteira custa a mais no smile de mercado é o ajuste, vezes a chance de a barreira
//  não ser tocada: depois do toque o hedge é desfeito. É uma regra de mercado, e não um modelo: não garante ausência de arbitragem.
//
//  Aqui, com barreira longe, o resultado é a europeia com a vol do strike dela, exatamente. E in + out = essa europeia.

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>

#include "qf/xasset/barrier_formula.hpp"
#include "qf/xasset/lookback_formula.hpp"

namespace qf::xa::gmc::barrier {

struct SmilePrice {        // por unidade, sem desconto
    double one_vol = 0.0;  // com a vol do strike: a que o motor usa no XVA
    double smile = 0.0;    // com o smile inteiro
    double european = 0.0;
    double survival = 0.0; // chance de não tocar, com a vol no dinheiro
};
struct Terms {
    double S = 0.0, F = 0.0, T = 0.0, K = 0.0, H = 0.0;
    double w = 1.0;  // call 1, put -1
    bool up = false, in = false;
    double daily_sigma = 0.0;  // > 0: fixing diário, com esta vol no deslocamento da barreira
};

inline double black(double F, double K, double sd, double w) {
    const double d = std::log(F / K) / sd + 0.5 * sd;
    return w * (F * aad::normal_cdf(w * d) - K * aad::normal_cdf(w * (d - sd)));
}
// A carteira das três calls que tem o vega, a vanna e o volga pedidos: quanto ela custa a mais no smile
class Overhedge {
public:
    Overhedge(double F, double T, double atm, const std::function<double(double)>& vol) {
        const double root = std::sqrt(T), sd = atm * root;
        for (int j = 0; j < 3; ++j) {
            const double K = F * std::exp(0.6744897501960817 * (j - 1) * sd + 0.5 * sd * sd);
            const auto g = greeks(F, K, T, atm);
            for (int i = 0; i < 3; ++i) A_[i][j] = g[i];
            cost_[j] = black(F, K, vol(K) * root, 1.0) - black(F, K, sd, 1.0);
        }
    }
    using Greeks = std::array<double, 3>;
    static Greeks greeks(double F, double K, double T, double atm) {  // da europeia; vanna em ln do câmbio
        const double root = std::sqrt(T), sd = atm * root, d1 = std::log(F / K) / sd + 0.5 * sd, vega = F * root * 0.3989422804014327 * std::exp(-0.5 * d1 * d1);
        return {vega, vega * (1.0 - d1 / sd), vega * d1 * (d1 - sd) / atm};
    }
    // de uma função (ln do deslocamento do câmbio, vol), por diferenças
    static Greeks greeks(const std::function<double(double, double)>& f, double atm) {
        const double e = 1e-4, h = 1e-4;
        return {(f(0.0, atm + h) - f(0.0, atm - h)) / (2 * h), (f(e, atm + h) - f(e, atm - h) - f(-e, atm + h) + f(-e, atm - h)) / (4 * e * h),
                (f(0.0, atm + h) - 2 * f(0.0, atm) + f(0.0, atm - h)) / (h * h)};
    }
    double operator()(const Greeks& g) const {
        const double D = det(A_);
        double sum = 0.0;
        for (int j = 0; j < 3; ++j) {
            auto m = A_;
            for (int i = 0; i < 3; ++i) m[i][j] = g[i];
            sum += det(m) / D * cost_[j];
        }
        return sum;
    }

private:
    using M3 = std::array<std::array<double, 3>, 3>;
    static double det(const M3& m) {
        return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    }
    M3 A_{};  // [grego][call]
    std::array<double, 3> cost_{};
};

// `atm`: vol no dinheiro. `vol(K)`: vol do strike
inline SmilePrice smile_price(const Terms& t, double atm, const std::function<double(double)>& vol) {
    const double root = std::sqrt(t.T), sd = atm * root, lnH = std::log(t.H) + (t.up ? 1.0 : -1.0) * kDailyShift * t.daily_sigma;
    auto out = [&](double x, double s) { return alive_payoff<double>(std::log(t.S) + x, std::log(t.F) + x, lnH, s * s * t.T, t.K, t.w, t.up); };
    SmilePrice o;
    const double sk = vol(t.K), flat = black(t.F, t.K, sd, t.w);
    o.european = black(t.F, t.K, sk * root, t.w);
    o.one_vol = out(0.0, sk);
    o.survival = no_touch(std::log(t.S), std::log(t.F), lnH, sd * sd, t.up);
    const double base = out(0.0, atm);
    const Overhedge hedge(t.F, t.T, atm, vol);
    // o que a regra erra na europeia do próprio strike, na proporção em que a barreira ainda é essa europeia
    const double miss = o.european - flat - hedge(Overhedge::greeks(t.F, t.K, t.T, atm));
    o.smile = std::clamp(base + o.survival * hedge(Overhedge::greeks(out, atm)) + (flat > 0.0 ? base / flat : 0.0) * miss, 0.0, o.european);
    if (t.in) o.one_vol = o.european - o.one_vol, o.smile = o.european - o.smile;
    return o;
}

// Lookback com smile: ESCADA DE TOQUES. O que passa de L é a soma, nível a nível, da chance de o câmbio tocar H:
//     E[ (máximo - L)^+ ] = integral de P(tocar H) dH, H > L
// Com uma vol só, P(tocar H) sai da reflexão. O smile mexe em duas partes dela:
//     P(tocar H) = P(S_T > H) / P(S_T > H | tocou H)
//   em cima    a digital de H com a vol e a inclinação do smile em H
//   embaixo    1/2 na reflexão; com inclinação b = d vol / d ln K, 1/2 - phi(0) b E[ raiz(tempo que resta) | tocou ].
//              Essa média sai da fórmula de Bachelier. Supõe que a inclinação anda junto com o câmbio
inline double touch_ladder(double S, double F, double T, double L, double s, const std::function<double(double)>& vol) {
    constexpr int n = 400;
    const double root = std::sqrt(T), h = 7.0 * vol(L) * root / n;
    double sum = 0.0;
    for (int j = 0; j < n; ++j) {
        const double lnH = std::log(L) + s * (j + 0.5) * h, H = std::exp(lnH), v = vol(H), sd = v * root, slope = (vol(H * std::exp(0.01)) - vol(H * std::exp(-0.01))) / 0.02;
        const double d2 = std::log(F / H) / sd - 0.5 * sd, flat = aad::normal_cdf(s * d2);
        const double b = std::fabs(lnH - std::log(S)) / sd, tail = aad::normal_cdf(-b);
        if (flat < 1e-14 || tail < 1e-14) break;
        const double left = root * 2.5066282746310002 * (aad::normal_pdf(b) - b * tail) / (2.0 * tail);
        const double digital = std::max(flat - s * aad::normal_pdf(d2) * root * slope, 0.0), after = std::clamp(0.5 - s * 0.3989422804014327 * left * slope, 0.1, 0.9);
        sum += std::min((1.0 - no_touch(std::log(S), std::log(F), lnH, sd * sd, s > 0.0)) * digital / flat * 0.5 / after, 1.0) * H * h;
    }
    return sum;
}
// Lookback que começa hoje. K = 0: strike flutuante, que usa a vol no dinheiro; a europeia de comparação tem strike no câmbio de hoje
inline SmilePrice lookback_smile_price(double S, double F, double T, double K, bool call, double daily_sigma, double atm, const std::function<double(double)>& vol) {
    const bool floating = !(K > 0.0);
    const double s = call != floating ? 1.0 : -1.0, shift = s * kDailyShift * daily_sigma, L = floating ? S : s * std::max(s * S, s * K), known = s * (L - (floating ? F : K));
    auto value = [&](double sigma) { return known + std::exp(-shift) * lookback::beyond<double>(std::log(S), std::log(F), std::log(L) + shift, sigma * sigma * T, s); };
    SmilePrice o;
    o.survival = 1.0;
    const double k = floating ? S : K, from = L * std::exp(shift);
    o.european = black(F, k, vol(k) * std::sqrt(T), call ? 1.0 : -1.0);
    o.one_vol = value(floating ? atm : vol(K));
    o.smile = value(atm) + std::exp(-shift) * (touch_ladder(S, F, T, from, s, vol) - touch_ladder(S, F, T, from, s, [&](double) { return atm; }));  // sem smile, a diferença é zero
    return o;
}

}  // namespace qf::xa::gmc::barrier
