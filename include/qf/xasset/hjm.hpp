#pragma once
// =============================================================================
//  HJM gaussiano de 1 fator com drift discreto (docs/arquitetura/guia_hjm_mensal.md, §3.2 e §10)
// =============================================================================
//
// A curva inteira é o estado: forwards f(t_i, t_j) em vértices uniformes
// t_j = j h, cada uma valendo no intervalo [t_j, t_j + h). O passo de tempo é
// o mesmo h (requisito do drift discreto).
//
//   título      P(t_i, t_k) = exp( -h sum_{j=i}^{k-1} f(t_i, t_j) )
//   numerário   B(t_n)      = exp(  h sum_{i=0}^{n-1} f(t_i, t_i) )      (conta DI na grade)
//   passo       f(t_{i+1}, t_j) = f(t_i, t_j) + mu_{j-i} h + s_{j-i} sqrt(h) Z,   j >= i+1
//
// Vol: a do Hull-White, sigma(t,T) = sigma e^{-a(T-t)}, média no intervalo do
// vértice, para que h sum_{l=i}^{k-1} s_{l-i} = sigma B(t_k - t_i) exatamente:
//
//   s_d = sigma (e^{-a d h} - e^{-a (d+1) h}) / (a h)
//
// Drift (1 fator; com vários fatores, troque os quadrados por normas):
//
//   Discrete    mu_d = (h/2) [ (sum_{l=1}^{d} s_l)^2 - (sum_{l=1}^{d-1} s_l)^2 ]
//               => E[P(t_i,t_k)/B(t_i)] = P(0,t_k) EXATAMENTE, para qualquer h
//   Continuous  mu_d = s_d h sum_{l=0}^{d-1} s_l      (sigma(t,T) int_t^T sigma, discretizado)
//               => viés O(h) no nível da curva; existe só para mostrar o erro
//
// O modelo não guarda o cubo: cada caminho carrega só o vetor de forwards
// (M números) e as estatísticas são acumuladas durante a simulação (docs/arquitetura/guia_hjm_mensal.md §5).

#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <vector>

#include "qf/rng.hpp"
#include "qf/xasset/brl_swaps.hpp"
#include "qf/xasset/market.hpp"

namespace qf::xa {

enum class HjmDrift { Discrete, Continuous };

// Vol do passo de t_i a t_{i+1}:
//   Left     Euler puro: sigma(t_i, T), avaliada no início do passo
//   StepRms  raiz da média de sigma(u,T)^2 em u no passo: a variância de cada forward
//            no passo fica exata. Para o HW: s_d x sqrt((e^{2ah} - 1)/(2ah)).
//   BondRms  escolhe s para que a variância de cada TÍTULO DESCONTADO P(t,T)/B(t),
//            com T na grade, seja a do modelo contínuo: h sum_{d=1}^{D} s_d =
//            sigma x RMS de B(x) em x no intervalo [D h, (D+1) h]. No HW, a
//            distribuição de D(t)P(t,T) fica EXATA na grade (docs/arquitetura/guia_hjm_mensal.md, seção 10).
enum class HjmVol { Left, StepRms, BondRms };

struct HjmSpec {
    double h = 1.0 / 12.0;  // passo de tempo = espaçamento dos vértices (anos)
    double horizon = 5.0;   // último vencimento que a curva precisa cobrir
    HjmDrift drift = HjmDrift::Discrete;
    HjmVol vol = HjmVol::BondRms;
};

class GaussianHjm1F {
public:
    struct Path {
        std::vector<double> f;  // f[j] = f(t_i, t_j); só j >= i importa
        double log_b = 0.0;     // ln B(t_i)
        std::size_t i = 0;      // data atual
    };

    GaussianHjm1F(const Market& m, std::size_t curve, HjmSpec spec) : spec_(spec) {
        if (spec.h <= 0.0 || spec.horizon < spec.h) throw std::invalid_argument("HJM: h e horizonte invalidos");
        const RateFactor& rf = m.rates.at(curve);
        a_ = rf.a;
        sigma_ = rf.sigma;
        M_ = static_cast<std::size_t>(std::llround(spec.horizon / spec.h));
        const double h = spec.h;
        f0_.resize(M_);
        for (std::size_t j = 0; j < M_; ++j)
            f0_[j] = -std::log(df0(m, curve, (j + 1) * h) / df0(m, curve, j * h)) / h;  // reprecifica a curva na grade
        s_.resize(M_ + 1);
        mu_.assign(M_ + 1, 0.0);
        for (std::size_t d = 0; d <= M_; ++d)
            s_[d] = a_ > 1e-12 ? sigma_ * (std::exp(-a_ * d * h) - std::exp(-a_ * (d + 1) * h)) / (a_ * h) : sigma_;
        if (spec.vol == HjmVol::StepRms && a_ > 1e-12) {
            const double k = std::sqrt(std::expm1(2.0 * a_ * h) / (2.0 * a_ * h));
            for (double& s : s_) s *= k;
        }
        if (spec.vol == HjmVol::BondRms) {
            // C_D = sigma sqrt( (1/h) int_{Dh}^{(D+1)h} B(x)^2 dx ),  B(x) = (1 - e^{-a x})/a
            // (Simpson composto: B^2 é suave; evita o cancelamento da fórmula fechada em x pequeno)
            auto B = [&](double x) { return a_ > 1e-12 ? -std::expm1(-a_ * x) / a_ : x; };
            auto C = [&](std::size_t D) {
                const int k = 32;
                const double x0 = D * h, dx = h / k;
                double s = 0.0;
                for (int q = 0; q <= k; ++q) {
                    const double b = B(x0 + q * dx);
                    s += (q == 0 || q == k ? 1.0 : (q % 2 ? 4.0 : 2.0)) * b * b;
                }
                return sigma_ * std::sqrt(s * dx / 3.0 / h);
            };
            // h sum_{d=1}^{D} s_d = C_D para D >= 1 (telescópica a partir de zero: s_1 = C_1/h).
            // C_0 não tem onde entrar (a taxa do primeiro período já é conhecida em t_i),
            // mas também não faz falta: o choque do passo l < n pesa em P(t_n,T)/B(t_n)
            // com D = K-1-l >= K-n >= 1 sempre que T > t_n. Na grade, a distribuição fica exata.
            double prev = 0.0;
            s_[0] = C(0) / h;  // só usado pelo drift contínuo
            for (std::size_t d = 1; d <= M_; ++d) {
                const double c = C(d);
                s_[d] = (c - prev) / h;
                prev = c;
            }
        }
        double sum = 0.0;  // sum_{l=1}^{d-1} s_l
        for (std::size_t d = 1; d <= M_; ++d) {
            if (spec.drift == HjmDrift::Discrete)
                mu_[d] = 0.5 * h * ((sum + s_[d]) * (sum + s_[d]) - sum * sum);
            else
                mu_[d] = s_[d] * h * (s_[0] + sum);
            sum += s_[d];
        }
        sqrt_h_ = std::sqrt(h);
    }

    double h() const { return spec_.h; }
    std::size_t n_forwards() const { return M_; }
    double time(std::size_t i) const { return i * spec_.h; }
    std::size_t index_of(double t) const {
        const double k = t / spec_.h;
        const auto i = static_cast<std::size_t>(std::llround(k));
        if (std::fabs(k - static_cast<double>(i)) > 1e-9 || i > M_)
            throw std::invalid_argument("HJM: data fora da grade de vertices");
        return i;
    }

    Path start() const { return Path{f0_, 0.0, 0}; }

    // Um passo de t_i para t_{i+1} com o choque z ~ N(0,1).
    void step(Path& p, double z) const {
        const std::size_t i = p.i;
        if (i >= M_) throw std::out_of_range("HJM: alem do horizonte");
        p.log_b += p.f[i] * spec_.h;  // a conta DI rende f(t_i, t_i) no passo
        const double w = sqrt_h_ * z;
        for (std::size_t j = i + 1; j < M_; ++j) {
            const std::size_t d = j - i;
            p.f[j] += mu_[d] * spec_.h + s_[d] * w;
        }
        ++p.i;
    }

    // P(t_i, t_k) no caminho, k >= i
    double bond(const Path& p, std::size_t k) const {
        double s = 0.0;
        for (std::size_t j = p.i; j < k; ++j) s += p.f[j];
        return std::exp(-spec_.h * s);
    }
    double discount(const Path& p) const { return std::exp(-p.log_b); }  // D(t_i) = 1/B(t_i)

    // Var[ ln( P(t_n, t_K) / B(t_n) ) ], EXATA no modelo discreto (n <= K):
    //   o choque Z_l (passo l -> l+1) entra com peso -h^{3/2} sum_{d=1}^{K-1-l} s_d
    //   (forwards j = l+1..K-1: as de j < n já viraram numerário, as de j >= n estão no título)
    double discounted_bond_logvar(std::size_t n, std::size_t K) const {
        const double h = spec_.h;
        double v = 0.0;
        for (std::size_t l = 0; l < n; ++l) {
            double S = 0.0;
            for (std::size_t d = 1; d + l < K; ++d) S += s_[d];
            v += h * h * h * S * S;
        }
        return v;
    }

    // E[1/B(t_n)] / P(0, t_n) - 1, EXATO (sem Monte Carlo), para n = 1..M.
    // O modelo é linear em Z, então ln(1/B(t_n)) é normal:
    //   f(t_i,t_i) = f0_i + sum_{l<i} (mu_{i-l} h + s_{i-l} sqrt(h) Z_l)
    //   ln(1/B(t_n)) = -h sum_{i<n} f(t_i,t_i)
    //   média  = ln P(0,t_n) - h^2 sum_{i=1}^{n-1} U_i,   U_i = sum_{d=1}^{i} mu_d
    //   var    = h^3 sum_{k=1}^{n-1} S_k^2,               S_k = sum_{d=1}^{k} s_d
    //   E[1/B] / P(0,t_n) = exp(-h^2 sum U_i + var/2)
    // Com o drift discreto, h^2 U_i = (h^3/2) S_i^2 e o expoente é ZERO.
    std::vector<double> level_bias_exact() const {
        const double h = spec_.h;
        std::vector<double> out(M_);
        double U = 0.0, S = 0.0, sumU = 0.0, sumS2 = 0.0;  // acumulados até i = n-1
        out[0] = 0.0;                                      // n = 1: B(t_1) = e^{h f0_0}, determinístico
        for (std::size_t n = 2; n <= M_; ++n) {
            const std::size_t i = n - 1;
            U += mu_[i];
            S += s_[i];
            sumU += U;
            sumS2 += S * S;
            out[n - 1] = std::expm1(-h * h * sumU + 0.5 * h * h * h * sumS2);
        }
        return out;
    }

private:
    HjmSpec spec_;
    double a_ = 0.0, sigma_ = 0.0, sqrt_h_ = 0.0;
    std::size_t M_ = 0;
    std::vector<double> f0_, s_, mu_;
};

// -----------------------------------------------------------------------------
//  Medidas, sem guardar o cubo
// -----------------------------------------------------------------------------
struct HjmMartingale {
    std::vector<double> t, mean, se, p0;  // E[1/B(t_n)], erro-padrão, P(0, t_n)
};

// E[1/B(t_n)] para todo n. Pares antitéticos (Z, -Z): cada par é uma amostra.
inline HjmMartingale hjm_martingale(const GaussianHjm1F& m, std::size_t n_pairs, std::uint64_t seed) {
    const std::size_t M = m.n_forwards();
    HjmMartingale r;
    r.t.resize(M);
    r.p0.resize(M);
    std::vector<double> s1(M, 0.0), s2(M, 0.0), z(M);
    const PathRng rng(seed);
    const GaussianHjm1F::Path init = m.start();
    for (std::size_t n = 0; n < M; ++n) {
        r.t[n] = m.time(n + 1);
        r.p0[n] = m.bond(init, n + 1);
    }
    for (std::size_t k = 0; k < n_pairs; ++k) {
        rng.gaussians(k, z);
        GaussianHjm1F::Path a = init, b = init;
        for (std::size_t n = 0; n < M; ++n) {
            m.step(a, z[n]);
            m.step(b, -z[n]);
            const double x = 0.5 * (m.discount(a) + m.discount(b));
            s1[n] += x;
            s2[n] += x * x;
        }
    }
    const double N = static_cast<double>(n_pairs);
    r.mean.resize(M);
    r.se.resize(M);
    for (std::size_t n = 0; n < M; ++n) {
        r.mean[n] = s1[n] / N;
        r.se[n] = std::sqrt(std::max(s2[n] / N - r.mean[n] * r.mean[n], 0.0) / (N - 1.0));
    }
    return r;
}

struct HjmProfile {
    std::vector<double> t, epe_disc, epe_se;  // E[D max(V,0)] em cada data da grade antes do vencimento
};

// EPE descontada de um DI x Pré com início em 0, em todas as datas da grade.
// D(t) V(t) = N s (A P(t,T)/B(t) - 1), s = +1 recebe pré.
inline HjmProfile hjm_epe_pre(const GaussianHjm1F& m, const SwapDiPre& sw, std::size_t n_pairs, std::uint64_t seed) {
    if (std::fabs(sw.start) > 1e-12) throw std::invalid_argument("hjm_epe_pre: so swaps com inicio em 0");
    const std::size_t K = m.index_of(sw.maturity);
    const double A = std::pow(1.0 + sw.fixed_rate, sw.tau());
    const double sgn = sw.receive_fixed ? 1.0 : -1.0;
    HjmProfile r;
    std::vector<double> s1(K, 0.0), s2(K, 0.0), z(K);
    const PathRng rng(seed);
    for (std::size_t k = 0; k < n_pairs; ++k) {
        rng.gaussians(k, z);
        GaussianHjm1F::Path a = m.start(), b = m.start();
        for (std::size_t i = 0; i < K; ++i) {
            if (i > 0) {
                m.step(a, z[i - 1]);
                m.step(b, -z[i - 1]);
            }
            auto dv = [&](const GaussianHjm1F::Path& p) {
                return std::max(sgn * sw.notional * (A * m.bond(p, K) * m.discount(p) - 1.0), 0.0);
            };
            const double x = 0.5 * (dv(a) + dv(b));
            s1[i] += x;
            s2[i] += x * x;
        }
    }
    const double N = static_cast<double>(n_pairs);
    for (std::size_t i = 0; i < K; ++i) {
        const double mean = s1[i] / N;
        r.t.push_back(m.time(i));
        r.epe_disc.push_back(mean);
        r.epe_se.push_back(std::sqrt(std::max(s2[i] / N - mean * mean, 0.0) / (N - 1.0)));
    }
    return r;
}

// EPE* exata do DI x Pré (recebe pré, início em 0) no modelo DISCRETO, em t_n:
// com o drift discreto, X = P(t_n,T)/B(t_n) é lognormal com E[X] = P(0,T), então
// vale a mesma fórmula do HW contínuo, só com a variância do modelo discreto.
// A diferença para hw_epe_pre_analytic é o erro de discretização puro, sem ruído de MC.
inline double hjm_epe_pre_exact(const GaussianHjm1F& m, const SwapDiPre& s, std::size_t n) {
    if (std::fabs(s.start) > 1e-12 || !s.receive_fixed) throw std::invalid_argument("hjm_epe_pre_exact: recebe pre, inicio 0");
    const std::size_t K = m.index_of(s.maturity);
    const double v = m.discounted_bond_logvar(n, K);
    const double F = std::pow(1.0 + s.fixed_rate, s.tau()) * m.bond(m.start(), K);
    if (v <= 0.0) return s.notional * std::max(F - 1.0, 0.0);
    const double d1 = (std::log(F) + 0.5 * v) / std::sqrt(v);
    return s.notional * (F * aad::normal_cdf(d1) - aad::normal_cdf(d1 - std::sqrt(v)));
}

// -----------------------------------------------------------------------------
//  Referência: EPE* do DI x Pré (recebe pré, início em 0) no Hull-White contínuo
// -----------------------------------------------------------------------------
//  D(t) V(t) = N (A X - 1), A = (1+K)^tau, X = D(t) P(t,T) lognormal com
//  E[X] = P(0,T) e Var[ln X] = sigma^2 int_0^t B(T-u)^2 du.  Então
//  EPE* = N [A P(0,T) N(d1) - N(d2)],  d1 = (ln(A P(0,T)) + v/2)/sqrt(v).
inline double hw_epe_pre_analytic(const Market& m, const SwapDiPre& s, double t) {
    const double a = m.rates[0].a, sg = m.rates[0].sigma, T = s.maturity;
    const double I = (t - 2.0 * (std::exp(-a * (T - t)) - std::exp(-a * T)) / a +
                      (std::exp(-2.0 * a * (T - t)) - std::exp(-2.0 * a * T)) / (2.0 * a)) /
                     (a * a);
    const double v = sg * sg * I;
    const double F = std::pow(1.0 + s.fixed_rate, s.tau()) * df0(m, 0, T);
    if (v <= 0.0) return s.notional * std::max(F - 1.0, 0.0);
    const double d1 = (std::log(F) + 0.5 * v) / std::sqrt(v);
    return s.notional * (F * aad::normal_cdf(d1) - aad::normal_cdf(d1 - std::sqrt(v)));
}

}  // namespace qf::xa
