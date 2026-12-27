#pragma once
// Gerador de normais POR CAMINHO.
//
// Cada caminho i tem a sua própria semente, derivada de (seed, i). Com isso:
//   - o resultado não depende de quantas threads rodam nem da ordem;
//   - "bump & revalue" com a mesma seed usa exatamente os mesmos números
//     (common random numbers), então a diferença finita mede só a
//     sensibilidade, sem ruído de amostragem extra.

#include <cmath>
#include <cstdint>
#include <vector>

#include "aad/number.hpp"  // normal_cdf(double)

namespace qf {

inline std::uint64_t splitmix64(std::uint64_t& s) {
    std::uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// xoshiro256** (Blackman & Vigna): rápido, período 2^256 - 1, estado de 32 bytes.
class Xoshiro256 {
public:
    explicit Xoshiro256(std::uint64_t seed) {
        for (auto& w : s_) w = splitmix64(seed);
    }
    std::uint64_t next() {
        const std::uint64_t result = rotl(s_[1] * 5, 7) * 9;
        const std::uint64_t t = s_[1] << 17;
        s_[2] ^= s_[0];
        s_[3] ^= s_[1];
        s_[1] ^= s_[2];
        s_[0] ^= s_[3];
        s_[2] ^= t;
        s_[3] = rotl(s_[3], 45);
        return result;
    }
    // Uniforme em (0, 1) aberto: nunca devolve 0 nem 1.
    double uniform() { return (static_cast<double>(next() >> 11) + 0.5) * 0x1.0p-53; }

private:
    static std::uint64_t rotl(std::uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }
    std::uint64_t s_[4];
};

// Inversa da normal acumulada: aproximação racional de Acklam (erro relativo
// ~1e-9) mais um passo de Halley, que leva à precisão de máquina. A inversa
// (em vez de Box-Muller) facilita trocar por Sobol no futuro.
inline double inverse_normal(double p) {
    static const double a[] = {-3.969683028665376e+01, 2.209460984245205e+02,
                               -2.759285104469687e+02, 1.383577518672690e+02,
                               -3.066479806614716e+01, 2.506628277459239e+00};
    static const double b[] = {-5.447609879822406e+01, 1.615858368580409e+02,
                               -1.556989798598866e+02, 6.680131188771972e+01,
                               -1.328068155288572e+01};
    static const double c[] = {-7.784894002430293e-03, -3.223964580411365e-01,
                               -2.400758277161838e+00, -2.549732539343734e+00,
                               4.374664141464968e+00,  2.938163982698783e+00};
    static const double d[] = {7.784695709041462e-03, 3.224671290700398e-01,
                               2.445134137142996e+00, 3.754408661907416e+00};
    const double p_low = 0.02425;
    double x;
    if (p < p_low) {
        const double q = std::sqrt(-2.0 * std::log(p));
        x = (((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
            ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
    } else if (p <= 1.0 - p_low) {
        const double q = p - 0.5;
        const double r = q * q;
        x = (((((a[0] * r + a[1]) * r + a[2]) * r + a[3]) * r + a[4]) * r + a[5]) * q /
            (((((b[0] * r + b[1]) * r + b[2]) * r + b[3]) * r + b[4]) * r + 1.0);
    } else {
        const double q = std::sqrt(-2.0 * std::log(1.0 - p));
        x = -(((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
            ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
    }
    // Refinamento de Halley
    const double e = aad::normal_cdf(x) - p;
    const double u = e * 2.50662827463100050242 * std::exp(0.5 * x * x);
    return x - u / (1.0 + 0.5 * x * u);
}

class PathRng {
public:
    explicit PathRng(std::uint64_t seed) : seed_(seed) {}

    // Preenche `out` (o tamanho já define a dimensão) com N(0,1) do caminho `path`.
    void gaussians(std::uint64_t path, std::vector<double>& out) const {
        std::uint64_t h = path;
        Xoshiro256 g(splitmix64(h) ^ seed_);
        for (double& z : out) z = inverse_normal(g.uniform());
    }

private:
    std::uint64_t seed_;
};

}  // namespace qf
