#pragma once
// =============================================================================
//  Wrong-way risk: intensidade de default estocástica, correlacionada com os juros
//  (docs/conceitos/hjm_multifator_vs_hull_white.md, §13)
// =============================================================================
//
//  lambda(t) = y(t) + psi(t)
//
//    CirPP     y é CIR:  dy = kappa (theta - y) dt + sigma sqrt(y) dW     (CIR++, Brigo-Alfonsi)
//              positivo (se psi >= 0); vol relativa ~ sigma / sqrt(y)
//    Gaussian  y é OU:   dy = -kappa y dt + sigma dW,  y(0) = 0            ("Hull-White do crédito")
//              pode ficar negativo; calibração exata na grade
//
//  psi é determinístico e reproduz a curva de crédito de mercado Q(t):
//     E[ exp(-int_0^t lambda) ] = Q(t)   =>   Psi(t) = int_0^t psi = -ln Q(t) + c(t),
//     c(t) = ln E[ exp(-int_0^t y) ]   (CIR: fórmula fechada; Gaussian: Var/2 do esquema discreto)
//
//  Correlação: dW = rho dW_r + sqrt(1 - rho^2) dW_perp, com W_r o browniano de UM fator
//  de juros (o de nível da PCA: rho > 0 = o crédito piora quando os juros sobem).
//  O passo mensal dos juros é dividido em `substeps` subpassos; o choque mensal do
//  fator é a soma dos choques dos subpassos (normalizada), então continua N(0,1).
//
//  CVA com WWR, sem sortear o tempo de default (estimador suave, bom para AAD):
//     CVA = LGD sum_i E[ D(t_i) V+(t_i) (S(t_i) - S(t_{i+1})) ],   S(t) = exp(-int_0^t lambda)
//  Como S(t) = exp(-I_y(t)) exp(-Psi(t)), basta acumular por data
//     A_i = E[ D V+(t_i) e^{-I_y(t_i)} ],   B_i = E[ D V+(t_i) e^{-I_y(t_{i+1})} ]
//  e o CVA, para QUALQUER curva de mercado Q, é
//     CVA = LGD sum_i [ Q_i e^{-c_i} A_i - Q_{i+1} e^{-c_{i+1}} B_i ].
//  => o CR01 continua sem nova simulação; só os parâmetros da DINÂMICA (sigma, kappa, rho) exigem.

#include <cmath>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <vector>

#include "qf/xasset/hjm_mf.hpp"

namespace qf::xa {

enum class IntensityModel { CirPP, Gaussian };

struct IntensitySpec {
    IntensityModel model = IntensityModel::CirPP;
    double kappa = 0.5;       // reversão à média (por ano)
    double theta = 0.015;     // nível de longo prazo (CIR)
    double sigma = 0.08;      // CIR: vol de sqrt(y); Gaussian: vol absoluta (unidade de intensidade)
    double y0 = 0.015;        // CIR: valor inicial (Gaussian começa em 0)
    double rho = 0.0;         // correlação com o fator de juros `factor`
    std::size_t factor = 0;   // fator de juros correlacionado (0 = nível da PCA)
    std::size_t substeps = 4; // subpassos por passo da grade
};

inline const char* intensity_name(IntensityModel m) { return m == IntensityModel::CirPP ? "CIR++" : "gaussiana"; }

// c(t) = ln E[exp(-int_0^t y)] nas datas t_i = i h, i = 0..n
inline std::vector<double> intensity_log_expectation(const IntensitySpec& s, double h, std::size_t n) {
    std::vector<double> c(n + 1, 0.0);
    if (s.model == IntensityModel::CirPP) {
        const double k = s.kappa, th = s.theta, sg = s.sigma;
        const double g = std::sqrt(k * k + 2.0 * sg * sg);
        for (std::size_t i = 1; i <= n; ++i) {
            const double t = i * h, e = std::expm1(g * t);
            const double den = (g + k) * e + 2.0 * g;
            const double B = 2.0 * e / den;
            const double lnA = (2.0 * k * th / (sg * sg)) * std::log(2.0 * g * std::exp(0.5 * (k + g) * t) / den);
            c[i] = lnA - B * s.y0;
        }
    } else {
        // esquema discreto: y' = phi y + sigma sqrt(dt) w,  I' = I + dt y  (ponto da esquerda)
        const double dt = h / static_cast<double>(s.substeps), phi = 1.0 - s.kappa * dt;
        double vy = 0.0, cyi = 0.0, vi = 0.0;
        for (std::size_t i = 1; i <= n; ++i) {
            for (std::size_t q = 0; q < s.substeps; ++q) {
                const double vi2 = vi + 2.0 * dt * cyi + dt * dt * vy;
                const double cyi2 = phi * (cyi + dt * vy);
                const double vy2 = phi * phi * vy + s.sigma * s.sigma * dt;
                vi = vi2;
                cyi = cyi2;
                vy = vy2;
            }
            c[i] = 0.5 * vi;  // E[e^{-I}] = e^{Var/2} (média zero)
        }
    }
    return c;
}

struct WwrProfile {
    std::vector<double> t;     // t_0..t_{last-1}
    std::vector<double> epe;   // E[D V+]
    std::vector<double> A, B;  // E[D V+ e^{-I(t_i)}], E[D V+ e^{-I(t_{i+1})}]
    std::vector<double> s, s_se;  // E[e^{-I(t_i)}] e erro-padrão, i = 0..last
    std::vector<double> c;     // ln E_modelo[e^{-I(t_i)}], i = 0..last
    double h = 0.0;
    std::size_t n_paths = 0;
};

// Exposição do netting set e as estatísticas de crédito, caminho a caminho.
template <class Model>
WwrProfile ns_wwr_profile(const Model& m, const std::vector<GridSwap>& ns, const IntensitySpec& is,
                          std::size_t n_paths, std::uint64_t seed) {
    std::size_t last = 0;
    for (const auto& sw : ns) last = std::max(last, sw.maturity());
    if (last + 1 > m.n_tenors()) throw std::invalid_argument("ns_wwr_profile: trade alem do horizonte do modelo");
    const std::size_t K = m.factors(), S = std::max<std::size_t>(1, is.substeps);
    if (is.factor >= K) throw std::invalid_argument("ns_wwr_profile: fator de juros inexistente");
    if (std::fabs(is.rho) > 1.0) throw std::invalid_argument("ns_wwr_profile: |rho| > 1");
    const double h = m.h(), dt = h / static_cast<double>(S), sdt = std::sqrt(dt);
    const double rp = std::sqrt(1.0 - is.rho * is.rho), norm = 1.0 / std::sqrt(static_cast<double>(S));
    const std::size_t per = K - 1 + 2 * S;  // normais por passo: outros fatores, subpassos do fator, idiossincráticos

    WwrProfile r;
    r.h = h;
    r.n_paths = n_paths;
    r.c = intensity_log_expectation(is, h, last);
    std::vector<double> e1(last, 0.0), a(last, 0.0), b(last, 0.0), s1(last + 1, 0.0), s2(last + 1, 0.0);
    std::vector<double> g(per * last), z(K), cum, lb(last, 0.0);
    const PathRng rng(seed);
    for (std::size_t n = 0; n < n_paths; ++n) {
        rng.gaussians(n, g);
        auto p = m.start();
        double y = is.model == IntensityModel::CirPP ? is.y0 : 0.0, I = 0.0;
        for (std::size_t i = 0; i < last; ++i) {
            lb[i] = p.log_b;
            const double pos = std::max(detail_hjm::ns_disc_mtm(m, p, ns, BondMode::Prefix, cum, lb), 0.0);
            const double ei = std::exp(-I);
            e1[i] += pos;
            a[i] += pos * ei;
            s1[i] += ei;
            s2[i] += ei * ei;
            // passo t_i -> t_{i+1}: subpassos da intensidade, depois os juros
            const double* gi = &g[i * per];
            const double* u = gi + (K - 1);
            const double* w = u + S;
            double usum = 0.0;
            for (std::size_t q = 0; q < S; ++q) {
                const double dw = (is.rho * u[q] + rp * w[q]) * sdt;
                usum += u[q];
                if (is.model == IntensityModel::CirPP) {
                    const double yp = std::max(y, 0.0);  // full truncation
                    I += yp * dt;
                    y += is.kappa * (is.theta - yp) * dt + is.sigma * std::sqrt(yp) * dw;
                } else {
                    I += y * dt;
                    y += -is.kappa * y * dt + is.sigma * dw;
                }
            }
            for (std::size_t k = 0, o = 0; k < K; ++k) z[k] = k == is.factor ? usum * norm : gi[o++];
            m.step(p, z.data());
            b[i] += pos * std::exp(-I);
        }
        const double el = std::exp(-I);
        s1[last] += el;
        s2[last] += el * el;
    }
    const double N = static_cast<double>(n_paths);
    for (std::size_t i = 0; i < last; ++i) {
        r.t.push_back(i * h);
        r.epe.push_back(e1[i] / N);
        r.A.push_back(a[i] / N);
        r.B.push_back(b[i] / N);
    }
    for (std::size_t i = 0; i <= last; ++i) {
        const double mean = s1[i] / N;
        r.s.push_back(mean);
        r.s_se.push_back(std::sqrt(std::max(s2[i] / N - mean * mean, 0.0) / (N - 1.0)));
    }
    return r;
}

// CVA com WWR para a curva de crédito de mercado Q(t) (sem nova simulação)
inline double wwr_cva(const WwrProfile& r, const std::function<double(double)>& Q, double lgd) {
    double c = 0.0;
    for (std::size_t i = 0; i < r.t.size(); ++i) {
        const double qi = Q(r.t[i]) * std::exp(-r.c[i]), qn = Q(r.t[i] + r.h) * std::exp(-r.c[i + 1]);
        c += qi * r.A[i] - qn * r.B[i];
    }
    return lgd * c;
}

// O mesmo perfil, IGNORANDO a correlação: CVA = LGD sum EPE*(t_i) (Q_i - Q_{i+1})
inline double independent_cva(const WwrProfile& r, const std::function<double(double)>& Q, double lgd) {
    double c = 0.0;
    for (std::size_t i = 0; i < r.t.size(); ++i) c += r.epe[i] * (Q(r.t[i]) - Q(r.t[i] + r.h));
    return lgd * c;
}

// EPE* condicional ao default em [t_i, t_{i+1}): E[D V+ | default] = E[D V+ dS] / E[dS]
inline double conditional_epe(const WwrProfile& r, const std::function<double(double)>& Q, std::size_t i) {
    const double qi = Q(r.t[i]) * std::exp(-r.c[i]), qn = Q(r.t[i] + r.h) * std::exp(-r.c[i + 1]);
    return (qi * r.A[i] - qn * r.B[i]) / (qi * r.s[i] - qn * r.s[i + 1]);
}

}  // namespace qf::xa
