#pragma once
// =============================================================================
//  HJM gaussiano MULTIFATOR (forma de Musiela, vol por fator x tenor) e o
//  Hull-White multifator markoviano equivalente (docs/conceitos/hjm_multifator_vs_hull_white.md)
// =============================================================================
//
// Convenção (docs/conceitos/hjm_multifator_vs_hull_white.md §2):
//   - grade uniforme de passo h; o passo de tempo é igual ao espaçamento dos tenors;
//   - o estado é a curva indexada por TENOR (Musiela): g_i[tau] = f(t_i, t_i + tau h);
//   - a vol é uma matriz K x M de vols forward ANUALIZADAS (normais, em unidade de
//     taxa por raiz de ano), por fator e tenor, construída por PCA;
//   - o drift sai da não arbitragem com a integral da vol.
//
// Um passo (Musiela: a forward de tenor tau+1 vira a de tenor tau):
//
//   g_{i+1}[tau] = g_i[tau+1] + mu[tau+1] h + sqrt(h) sum_k S[k][tau+1] Z_k
//   ln B(t_{i+1}) = ln B(t_i) + h g_i[0]
//
// Com o passo igual ao espaçamento, a correção de Musiela é um deslocamento do
// vetor, SEM interpolação. É o mesmo modelo do GaussianHjm1F (hjm.hpp), que
// indexa por vencimento (f[j] = g[j - i]); o teste confere caminho a caminho.
//
// Regras de drift (por unidade de tempo, forward de tenor d, célula [d h, (d+1) h)):
//
//   Discrete        mu_d = sum_k S_kd h ( sum_{l=1}^{d-1} S_kl + S_kd / 2 )   exato na grade
//   IntegralStart   mu_d = sum_k S_kd h   sum_{l=0}^{d-1} S_kl                 int_0^{d h}
//   IntegralMid     mu_d = sum_k S_kd h ( sum_{l=0}^{d-1} S_kl + S_kd / 2 )   int_0^{(d+1/2) h}
//   IntegralEnd     mu_d = sum_k S_kd h   sum_{l=0}^{d}   S_kl                 int_0^{(d+1) h}
//
// As três "Integral" são discretizações de mu(tau) = sum_k sigma_k(tau) int_0^tau sigma_k(u) du;
// todas têm viés O(h) no nível. A diferença para a discreta é a célula do tenor 0
// (a taxa do próximo mês já é conhecida, não difunde) e a metade da própria célula.
//
// O Hull-White multifator (HwMarkov) é o caso em que cada linha da matriz é uma
// combinação de exponenciais no tenor: S[k][d] = sum_m c[k][m] q_m^d, q_m = e^{-b_m h}.
// Aí a curva inteira é função de J estados y_m (um por exponencial), e o modelo
// é o MESMO HJM discreto, simulado com J números em vez de M.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <type_traits>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "qf/rng.hpp"
#include "qf/xasset/brl_swaps.hpp"
#include "qf/xasset/data.hpp"
#include "qf/xasset/market.hpp"

namespace qf::xa {

// -----------------------------------------------------------------------------
//  A matriz de vol
// -----------------------------------------------------------------------------
struct ForwardVols {
    double h = 1.0 / 12.0;
    std::vector<std::vector<double>> s;  // s[k][d]: fator k, forward de tenor [d h, (d+1) h)

    std::size_t factors() const { return s.size(); }
    std::size_t tenors() const { return s.empty() ? 0 : s[0].size(); }

    // vol total da forward de tenor d (raiz da soma dos quadrados nos fatores)
    double total(std::size_t d) const {
        double v = 0.0;
        for (const auto& r : s) v += r[d] * r[d];
        return std::sqrt(v);
    }
    // correlação instantânea entre as forwards de tenor d1 e d2
    double corr(std::size_t d1, std::size_t d2) const {
        double c = 0.0;
        for (const auto& r : s) c += r[d1] * r[d2];
        return c / (total(d1) * total(d2));
    }
    // só os K primeiros fatores
    ForwardVols first(std::size_t K) const {
        ForwardVols v{h, {}};
        v.s.assign(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(std::min(K, s.size())));
        return v;
    }
    // 1 fator com a vol total de cada forward: mesmas vols, correlação 1 entre os tenors
    ForwardVols one_factor_same_vols() const {
        ForwardVols v{h, {std::vector<double>(tenors())}};
        for (std::size_t d = 0; d < tenors(); ++d) v.s[0][d] = total(d);
        return v;
    }
    // vols de um Hull-White 1F na grade: média de sigma e^{-a tau} na célula de cada tenor
    static ForwardVols hull_white(double a, double sigma, double h_, std::size_t M) {
        ForwardVols v{h_, {std::vector<double>(M + 1)}};
        for (std::size_t d = 0; d <= M; ++d)
            v.s[0][d] = a > 1e-12 ? sigma * (std::exp(-a * d * h_) - std::exp(-a * (d + 1) * h_)) / (a * h_) : sigma;
        return v;
    }
};

enum class DriftRule { Discrete, IntegralStart, IntegralMid, IntegralEnd };

inline const char* drift_rule_name(DriftRule r) {
    switch (r) {
        case DriftRule::Discrete: return "discreto (exato)";
        case DriftRule::IntegralStart: return "integral ate o inicio da celula";
        case DriftRule::IntegralMid: return "integral ate o meio da celula";
        default: return "integral ate o fim da celula";
    }
}

// mu[d], d = 0..M (mu[0] não é usado: a forward de tenor 0 não difunde mais)
inline std::vector<double> hjm_drift(const ForwardVols& v, DriftRule rule) {
    const std::size_t M = v.tenors();
    std::vector<double> mu(M, 0.0);
    for (const auto& s : v.s) {
        double cum = 0.0;  // sum_{l=1}^{d-1} s_l
        for (std::size_t d = 1; d < M; ++d) {
            const double sd = s[d];
            double I = 0.0;
            switch (rule) {
                case DriftRule::Discrete: I = cum + 0.5 * sd; break;
                case DriftRule::IntegralStart: I = s[0] + cum; break;
                case DriftRule::IntegralMid: I = s[0] + cum + 0.5 * sd; break;
                case DriftRule::IntegralEnd: I = s[0] + cum + sd; break;
            }
            mu[d] += sd * v.h * I;
            cum += sd;
        }
    }
    return mu;
}

// Forwards de hoje na grade: f0[d] = -ln(P(0,(d+1)h)/P(0,d h))/h, d = 0..M-1
inline std::vector<double> grid_forwards(const Market& m, std::size_t curve, double h, std::size_t M) {
    std::vector<double> f(M);
    for (std::size_t d = 0; d < M; ++d) f[d] = -std::log(df0(m, curve, (d + 1) * h) / df0(m, curve, d * h)) / h;
    return f;
}

// -----------------------------------------------------------------------------
//  Medidas exatas de qualquer HJM gaussiano com vol só do tenor (o modelo é
//  linear nos choques, então ln(P/B) é normal)
// -----------------------------------------------------------------------------
namespace detail_hjm {

// S[k][n] = sum_{d=1}^{n} s_k[d]
inline std::vector<std::vector<double>> cum_vols(const ForwardVols& v) {
    std::vector<std::vector<double>> S(v.factors(), std::vector<double>(v.tenors(), 0.0));
    for (std::size_t k = 0; k < v.factors(); ++k)
        for (std::size_t n = 1; n < v.tenors(); ++n) S[k][n] = S[k][n - 1] + v.s[k][n];
    return S;
}

}  // namespace detail_hjm

// E[1/B(t_n)] / P(0,t_n) - 1, n = 1..M-1 (índice n-1). Ver hjm.hpp, level_bias_exact.
inline std::vector<double> hjm_level_bias_exact(const ForwardVols& v, const std::vector<double>& mu) {
    const double h = v.h;
    const std::size_t M = v.tenors();
    const auto S = detail_hjm::cum_vols(v);
    std::vector<double> out(M - 1, 0.0);
    double U = 0.0, sumU = 0.0, sumS2 = 0.0;
    for (std::size_t n = 2; n < M; ++n) {
        const std::size_t i = n - 1;
        U += mu[i];
        sumU += U;
        for (std::size_t k = 0; k < v.factors(); ++k) sumS2 += S[k][i] * S[k][i];
        out[n - 1] = std::expm1(-h * h * sumU + 0.5 * h * h * h * sumS2);
    }
    return out;
}

// Var[ ln P(t_n, t_K) / B(t_n) ]: o choque Z_{l,k} pesa -h^{3/2} sum_{d=1}^{K-1-l} s_k[d]
inline double hjm_discounted_bond_logvar(const ForwardVols& v, std::size_t n, std::size_t K) {
    const double h = v.h;
    const auto S = detail_hjm::cum_vols(v);
    double var = 0.0;
    for (std::size_t l = 0; l < n; ++l)
        for (std::size_t k = 0; k < v.factors(); ++k) {
            const double w = S[k][K - 1 - l];
            var += h * h * h * w * w;
        }
    return var;
}

// Correlação entre ln P(t_n, t_K1)/B e ln P(t_n, t_K2)/B (exata)
inline double hjm_discounted_bond_corr(const ForwardVols& v, std::size_t n, std::size_t K1, std::size_t K2) {
    const auto S = detail_hjm::cum_vols(v);
    double c = 0.0, v1 = 0.0, v2 = 0.0;
    for (std::size_t l = 0; l < n; ++l)
        for (std::size_t k = 0; k < v.factors(); ++k) {
            const double a = S[k][K1 - 1 - l], b = S[k][K2 - 1 - l];
            c += a * b;
            v1 += a * a;
            v2 += b * b;
        }
    return c / std::sqrt(v1 * v2);
}

// -----------------------------------------------------------------------------
//  HJM na forma de Musiela
// -----------------------------------------------------------------------------
class HjmMusiela {
public:
    struct Path {
        std::vector<double> g;  // g[tau] = f(t_i, t_i + tau h)
        double log_b = 0.0;     // ln B(t_i)
        std::size_t i = 0;
    };

    HjmMusiela(std::vector<double> f0, ForwardVols v, DriftRule rule = DriftRule::Discrete)
        : f0_(std::move(f0)), v_(std::move(v)) {
        M_ = f0_.size();
        K_ = v_.factors();
        if (K_ == 0 || v_.tenors() < M_) throw std::invalid_argument("HjmMusiela: matriz de vol menor que a curva");
        h_ = v_.h;
        sqrt_h_ = std::sqrt(h_);
        mu_ = hjm_drift(v_, rule);
        st_.resize((M_ + 1) * K_);
        for (std::size_t d = 0; d < M_; ++d)
            for (std::size_t k = 0; k < K_; ++k) st_[d * K_ + k] = v_.s[k][d];
    }

    double h() const { return h_; }
    std::size_t n_tenors() const { return M_; }
    std::size_t factors() const { return K_; }
    const ForwardVols& vols() const { return v_; }
    const std::vector<double>& drift() const { return mu_; }
    std::size_t state_size() const { return M_; }

    Path start() const { return Path{f0_, 0.0, 0}; }

    // z: K normais independentes
    void step(Path& p, const double* z) const {
        double* g = p.g.data();
        p.log_b += g[0] * h_;
        for (std::size_t tau = 0; tau + 1 < M_; ++tau) {
            const std::size_t d = tau + 1;
            const double* s = &st_[d * K_];
            double w = 0.0;
            for (std::size_t k = 0; k < K_; ++k) w += s[k] * z[k];
            g[tau] = g[d] + mu_[d] * h_ + sqrt_h_ * w;
        }
        // g[M-1]: extrapolação flat. Só é lido além do horizonte original (tenor >= M - i).
        ++p.i;
    }

    double discount(const Path& p) const { return std::exp(-p.log_b); }

    // P(t_i, t_k) somando as forwards: O(k - i) por título (a implementação "ingênua")
    double bond(const Path& p, std::size_t k) const {
        double s = 0.0;
        for (std::size_t tau = 0; tau + p.i < k; ++tau) s += p.g[tau];
        return std::exp(-h_ * s);
    }

    // Somas acumuladas da curva do caminho, UMA vez por data: cum[n] = h sum_{tau<n} g[tau].
    // Depois, P(t_i, t_k) = exp(-cum[k - i]) em O(1).
    void prefix(const Path& p, std::vector<double>& cum) const {
        cum.resize(M_ + 1);
        cum[0] = 0.0;
        for (std::size_t tau = 0; tau < M_; ++tau) cum[tau + 1] = cum[tau] + h_ * p.g[tau];
    }

private:
    std::vector<double> f0_;
    ForwardVols v_;
    std::size_t M_ = 0, K_ = 0;
    double h_ = 0.0, sqrt_h_ = 0.0;
    std::vector<double> mu_, st_;  // st_[d K + k] = s[k][d]
};

// -----------------------------------------------------------------------------
//  PCA das variações mensais das forwards (tenor fixo), a partir do CSV
// -----------------------------------------------------------------------------
//  As forwards são as da interpolação flat-forward entre vértices (o padrão da
//  curva de DI): uma forward por intervalo entre vértices. A PCA é feita na
//  covariância anualizada dessas forwards; cada autovetor vira uma linha da
//  matriz de vol (vol do fator k no tenor d = raiz(lambda_k) v_k(célula de d)).
//  Além do último vértice, a vol do último intervalo é estendida (flat).

// Jacobi cíclico para matriz simétrica pequena: autovalores decrescentes e autovetores (colunas)
inline void sym_eigen(std::vector<std::vector<double>> A, std::vector<double>& val,
                      std::vector<std::vector<double>>& vec) {
    const std::size_t n = A.size();
    vec.assign(n, std::vector<double>(n, 0.0));
    for (std::size_t i = 0; i < n; ++i) vec[i][i] = 1.0;
    for (int sweep = 0; sweep < 100; ++sweep) {
        double off = 0.0;
        for (std::size_t p = 0; p < n; ++p)
            for (std::size_t q = p + 1; q < n; ++q) off += A[p][q] * A[p][q];
        if (off < 1e-30) break;
        for (std::size_t p = 0; p < n; ++p)
            for (std::size_t q = p + 1; q < n; ++q) {
                if (std::fabs(A[p][q]) < 1e-300) continue;
                const double th = 0.5 * (A[q][q] - A[p][p]) / A[p][q];
                const double t = (th >= 0 ? 1.0 : -1.0) / (std::fabs(th) + std::sqrt(th * th + 1.0));
                const double c = 1.0 / std::sqrt(t * t + 1.0), s = t * c;
                for (std::size_t k = 0; k < n; ++k) {
                    const double akp = A[k][p], akq = A[k][q];
                    A[k][p] = c * akp - s * akq;
                    A[k][q] = s * akp + c * akq;
                }
                for (std::size_t k = 0; k < n; ++k) {
                    const double apk = A[p][k], aqk = A[q][k];
                    A[p][k] = c * apk - s * aqk;
                    A[q][k] = s * apk + c * aqk;
                }
                for (std::size_t k = 0; k < n; ++k) {
                    const double vkp = vec[k][p], vkq = vec[k][q];
                    vec[k][p] = c * vkp - s * vkq;
                    vec[k][q] = s * vkp + c * vkq;
                }
            }
    }
    std::vector<std::size_t> idx(n);
    for (std::size_t i = 0; i < n; ++i) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&](std::size_t a, std::size_t b) { return A[a][a] > A[b][b]; });
    val.resize(n);
    std::vector<std::vector<double>> sorted(n, std::vector<double>(n));
    for (std::size_t j = 0; j < n; ++j) {
        val[j] = A[idx[j]][idx[j]];
        for (std::size_t i = 0; i < n; ++i) sorted[i][j] = vec[i][idx[j]];
    }
    vec = std::move(sorted);
}

struct PcaResult {
    ForwardVols all;                  // todos os fatores (reproduz a covariância empírica)
    std::vector<double> explained;    // fração da variância de cada fator
    std::vector<double> cell_end;     // fim de cada célula flat-forward (anos)
    std::size_t n_obs = 0;
};

inline PcaResult pca_forward_vols(const History& hist, const CurveColumns& cc, double h, std::size_t M) {
    const std::size_t P = cc.pillars.size();
    auto forwards = [&](std::size_t row) {
        std::vector<double> f(P);
        double prev_t = 0.0, prev_zt = 0.0;
        for (std::size_t c = 0; c < P; ++c) {
            const double t = cc.pillars[c];
            const double z = to_continuous(hist.at(row, cc.column(t)), t, cc.comp);
            f[c] = (z * t - prev_zt) / (t - prev_t);
            prev_t = t;
            prev_zt = z * t;
        }
        return f;
    };
    // variações anualizadas (divididas por raiz(dt))
    std::vector<std::vector<double>> dx;
    for (std::size_t r = 1; r < hist.size(); ++r) {
        const auto a = forwards(r - 1), b = forwards(r);
        const double sdt = std::sqrt(hist.dt(r));
        std::vector<double> d(P);
        for (std::size_t c = 0; c < P; ++c) d[c] = (b[c] - a[c]) / sdt;
        dx.push_back(std::move(d));
    }
    const double N = static_cast<double>(dx.size());
    std::vector<double> mean(P, 0.0);
    for (const auto& d : dx)
        for (std::size_t c = 0; c < P; ++c) mean[c] += d[c] / N;
    std::vector<std::vector<double>> C(P, std::vector<double>(P, 0.0));
    for (const auto& d : dx)
        for (std::size_t i = 0; i < P; ++i)
            for (std::size_t j = 0; j < P; ++j) C[i][j] += (d[i] - mean[i]) * (d[j] - mean[j]) / (N - 1.0);

    std::vector<double> lam;
    std::vector<std::vector<double>> V;
    sym_eigen(C, lam, V);

    PcaResult r;
    r.n_obs = dx.size();
    r.cell_end = cc.pillars;
    double tot = 0.0;
    for (double l : lam) tot += std::max(l, 0.0);
    r.all.h = h;
    r.all.s.assign(P, std::vector<double>(M + 1, 0.0));
    for (std::size_t k = 0; k < P; ++k) {
        r.explained.push_back(std::max(lam[k], 0.0) / tot);
        // sinal: o maior componente em módulo fica positivo
        double big = 0.0;
        for (std::size_t c = 0; c < P; ++c)
            if (std::fabs(V[c][k]) > std::fabs(big)) big = V[c][k];
        const double sg = big < 0 ? -1.0 : 1.0;
        const double sl = std::sqrt(std::max(lam[k], 0.0));
        for (std::size_t d = 0; d <= M; ++d) {
            const double mid = (d + 0.5) * h;
            std::size_t c = 0;
            while (c + 1 < P && mid > cc.pillars[c]) ++c;
            r.all.s[k][d] = sg * sl * V[c][k];
        }
    }
    return r;
}

// -----------------------------------------------------------------------------
//  Ajuste por exponenciais e o Hull-White multifator markoviano
// -----------------------------------------------------------------------------
struct ExpVolFit {
    double h = 1.0 / 12.0;
    std::vector<double> b;               // J taxas de decaimento (reversões à média), por ano
    std::vector<std::vector<double>> c;  // c[k][m]: carga do fator k na exponencial m
    double rel_err = 0.0;                // ||S - S_fit|| / ||S|| (tenors 1..M)

    std::size_t states() const { return b.size(); }
    ForwardVols vols(std::size_t M) const {
        ForwardVols v{h, std::vector<std::vector<double>>(c.size(), std::vector<double>(M + 1, 0.0))};
        for (std::size_t k = 0; k < c.size(); ++k)
            for (std::size_t d = 0; d <= M; ++d)
                for (std::size_t m = 0; m < b.size(); ++m) v.s[k][d] += c[k][m] * std::exp(-b[m] * h * d);
        return v;
    }
};

// Mínimos quadrados de cada linha de S na base {e^{-b_m d h}}, para b dado (tenors 1..M)
inline ExpVolFit fit_exp_vols(const ForwardVols& v, const std::vector<double>& b) {
    const std::size_t J = b.size(), M = v.tenors() - 1;
    ExpVolFit f;
    f.h = v.h;
    f.b = b;
    std::vector<std::vector<double>> G(J, std::vector<double>(J, 0.0));
    auto basis = [&](std::size_t m, std::size_t d) { return std::exp(-b[m] * v.h * d); };
    for (std::size_t d = 1; d <= M; ++d)
        for (std::size_t i = 0; i < J; ++i)
            for (std::size_t j = 0; j < J; ++j) G[i][j] += basis(i, d) * basis(j, d);
    double num = 0.0, den = 0.0;
    for (const auto& s : v.s) {
        std::vector<std::vector<double>> A = G;
        std::vector<double> y(J, 0.0);
        for (std::size_t d = 1; d <= M; ++d)
            for (std::size_t i = 0; i < J; ++i) y[i] += basis(i, d) * s[d];
        // Gauss com pivô parcial
        for (std::size_t i = 0; i < J; ++i) {
            std::size_t piv = i;
            for (std::size_t r = i + 1; r < J; ++r)
                if (std::fabs(A[r][i]) > std::fabs(A[piv][i])) piv = r;
            std::swap(A[i], A[piv]);
            std::swap(y[i], y[piv]);
            for (std::size_t r = i + 1; r < J; ++r) {
                const double w = A[r][i] / A[i][i];
                for (std::size_t q = i; q < J; ++q) A[r][q] -= w * A[i][q];
                y[r] -= w * y[i];
            }
        }
        std::vector<double> x(J);
        for (std::size_t ii = J; ii-- > 0;) {
            double t = y[ii];
            for (std::size_t q = ii + 1; q < J; ++q) t -= A[ii][q] * x[q];
            x[ii] = t / A[ii][ii];
        }
        for (std::size_t d = 1; d <= M; ++d) {
            double fit = 0.0;
            for (std::size_t m = 0; m < J; ++m) fit += x[m] * basis(m, d);
            num += (s[d] - fit) * (s[d] - fit);
            den += s[d] * s[d];
        }
        f.c.push_back(std::move(x));
    }
    f.rel_err = std::sqrt(num / den);
    return f;
}

// Procura as J reversões à média numa grade log (0 incluído para o primeiro estado: o fator de nível)
inline ExpVolFit fit_exp_vols_search(const ForwardVols& v, std::size_t J) {
    std::vector<double> cand{0.0};
    for (double x = 0.02; x < 20.0; x *= 1.25) cand.push_back(x);
    ExpVolFit best;
    best.rel_err = std::numeric_limits<double>::infinity();
    std::vector<std::size_t> idx(J);
    // busca exaustiva em combinações crescentes (J <= 3 é barato)
    auto rec = [&](auto&& self, std::size_t m, std::size_t from) -> void {
        if (m == J) {
            std::vector<double> b(J);
            for (std::size_t q = 0; q < J; ++q) b[q] = cand[idx[q]];
            ExpVolFit f = fit_exp_vols(v, b);
            if (f.rel_err < best.rel_err) best = std::move(f);
            return;
        }
        for (std::size_t i = from; i < cand.size(); ++i) {
            // reversões bem separadas (razão >= 2,5): exponenciais quase iguais dão cargas
            // enormes de sinais opostos (base mal condicionada) sem ganho real
            if (m > 0 && cand[idx[m - 1]] > 0.0 && cand[i] < 2.5 * cand[idx[m - 1]]) continue;
            idx[m] = i;
            self(self, m + 1, i + 1);
        }
    };
    rec(rec, 0, 0);
    return best;
}

// O mesmo HJM discreto, com S[k][d] = sum_m c[k][m] q_m^d, simulado com J estados:
//
//   f(t_i, t_j) = f0_j + h (Mc[j] - Mc[j-i]) + sum_m q_m^{j-i} y_m(i)
//   y_m(i+1)    = q_m ( y_m(i) + sqrt(h) sum_k c[k][m] Z_k )
//
// com Mc[n] = sum_{d=1}^n mu_d (o drift acumulado só depende do tenor). Título e
// numerário saem em O(J) com somas acumuladas pré-calculadas.
class HwMarkov {
public:
    struct Path {
        std::vector<double> y;
        double log_b = 0.0;
        std::size_t i = 0;
    };

    HwMarkov(std::vector<double> f0, ExpVolFit fit) : fit_(std::move(fit)) {
        M_ = f0.size();
        J_ = fit_.states();
        K_ = fit_.c.size();
        h_ = fit_.h;
        sqrt_h_ = std::sqrt(h_);
        const ForwardVols v = fit_.vols(M_);
        mu_ = hjm_drift(v, DriftRule::Discrete);
        F0_.assign(M_ + 1, 0.0);
        for (std::size_t j = 0; j < M_; ++j) F0_[j + 1] = F0_[j] + f0[j];
        Mc_.assign(M_ + 1, 0.0);
        for (std::size_t n = 1; n <= M_; ++n) Mc_[n] = Mc_[n - 1] + (n < mu_.size() ? mu_[n] : 0.0);
        MC2_.assign(M_ + 2, 0.0);
        for (std::size_t n = 0; n <= M_; ++n) MC2_[n + 1] = MC2_[n] + Mc_[n];
        q_.resize(J_);
        G_.assign(J_, std::vector<double>(M_ + 1, 0.0));
        for (std::size_t m = 0; m < J_; ++m) {
            q_[m] = std::exp(-fit_.b[m] * h_);
            double p = 1.0;
            for (std::size_t n = 0; n < M_; ++n) {
                G_[m][n + 1] = G_[m][n] + p;
                p *= q_[m];
            }
        }
        ct_.assign(J_ * K_, 0.0);
        for (std::size_t m = 0; m < J_; ++m)
            for (std::size_t k = 0; k < K_; ++k) ct_[m * K_ + k] = fit_.c[k][m];
    }

    double h() const { return h_; }
    std::size_t n_tenors() const { return M_; }
    std::size_t factors() const { return K_; }
    std::size_t state_size() const { return J_; }

    Path start() const { return Path{std::vector<double>(J_, 0.0), 0.0, 0}; }

    double short_rate(const Path& p) const {
        double r = F0_[p.i + 1] - F0_[p.i] + h_ * Mc_[p.i];
        for (double y : p.y) r += y;
        return r;
    }

    void step(Path& p, const double* z) const {
        p.log_b += h_ * short_rate(p);
        for (std::size_t m = 0; m < J_; ++m) {
            double w = 0.0;
            for (std::size_t k = 0; k < K_; ++k) w += ct_[m * K_ + k] * z[k];
            p.y[m] = q_[m] * (p.y[m] + sqrt_h_ * w);
        }
        ++p.i;
    }

    double discount(const Path& p) const { return std::exp(-p.log_b); }

    // P(t_i, t_k) em O(J)
    double bond(const Path& p, std::size_t k) const {
        const std::size_t i = p.i, n = k - i;
        double s = (F0_[k] - F0_[i]) + h_ * ((MC2_[k] - MC2_[i]) - MC2_[n]);
        for (std::size_t m = 0; m < J_; ++m) s += p.y[m] * G_[m][n];
        return std::exp(-h_ * s);
    }

private:
    ExpVolFit fit_;
    std::size_t M_ = 0, J_ = 0, K_ = 0;
    double h_ = 0.0, sqrt_h_ = 0.0;
    std::vector<double> mu_, F0_, Mc_, MC2_, q_, ct_;
    std::vector<std::vector<double>> G_;
};

// -----------------------------------------------------------------------------
//  Exposição de um netting set de swaps pré x DI, sem guardar o cubo
// -----------------------------------------------------------------------------
//  Cada trade: fluxos fixos a_c em t_{k_c} (cupons; o último inclui o principal) contra
//  a perna DI com as mesmas datas de pagamento. Com troca de principal no fim, a
//  perna DI vale N B(t)/B(t_r) em t, com t_r a última data de pagamento <= t (ou 0).
//  Descontado (D = 1/B):
//     D(t) V(t) = sign [ sum_{c: k_c > i} a_c P(t_i, t_{k_c}) / B(t_i) - N / B(t_r) ]
//  O bullet (um fluxo N (1+K)^tau em T, t_r = 0) é o DI x Pré do resto do projeto.
struct GridSwap {
    std::vector<std::size_t> k;  // índices na grade dos fluxos fixos (crescentes)
    std::vector<double> a;       // valores dos fluxos fixos
    double notional = 1e6;
    double sign = 1.0;           // +1 recebe pré
    std::size_t maturity() const { return k.back(); }
};

inline GridSwap grid_bullet(double rate, double T, double notional, bool receive_fixed, double h) {
    const auto K = static_cast<std::size_t>(std::llround(T / h));
    return GridSwap{{K}, {notional * std::pow(1.0 + rate, T)}, notional, receive_fixed ? 1.0 : -1.0};
}

// Pré com cupons semestrais (taxa 252 exponencial, cupom = (1+K)^0.5 - 1) contra DI
inline GridSwap grid_coupon_swap(double rate, double T, double notional, bool receive_fixed, double h) {
    GridSwap s;
    s.notional = notional;
    s.sign = receive_fixed ? 1.0 : -1.0;
    const double cpn = notional * (std::pow(1.0 + rate, 0.5) - 1.0);
    const auto K = static_cast<std::size_t>(std::llround(T / h));
    const auto step = static_cast<std::size_t>(std::llround(0.5 / h));
    for (std::size_t k = K % step == 0 ? step : K % step; k <= K; k += step) {
        s.k.push_back(k);
        s.a.push_back(cpn + (k == K ? notional : 0.0));
    }
    return s;
}

enum class BondMode { Naive, Prefix };

struct NsExposure {
    std::vector<double> t, epe, ene, epe_se;  // descontadas: E[D max(V,0)], E[D max(-V,0)]
    double sim_seconds = 0.0, total_seconds = 0.0;
    std::size_t n_paths = 0;
};

namespace detail_hjm {

template <class Model>
double ns_disc_mtm(const Model& m, const typename Model::Path& p, const std::vector<GridSwap>& ns,
                   BondMode mode, std::vector<double>& cum, const std::vector<double>& log_b) {
    const double D = m.discount(p);
    double v = 0.0;
    if constexpr (std::is_same_v<Model, HjmMusiela>) {
        if (mode == BondMode::Prefix) m.prefix(p, cum);
    }
    for (const auto& s : ns) {
        if (s.maturity() <= p.i) continue;
        double fixed = 0.0;
        std::size_t reset = 0;  // última data de pagamento <= t_i
        for (std::size_t c = 0; c < s.k.size(); ++c) {
            if (s.k[c] <= p.i) {
                reset = s.k[c];
                continue;
            }
            double P;
            if constexpr (std::is_same_v<Model, HjmMusiela>)
                P = mode == BondMode::Prefix ? std::exp(-cum[s.k[c] - p.i]) : m.bond(p, s.k[c]);
            else
                P = m.bond(p, s.k[c]);
            fixed += s.a[c] * P;
        }
        v += s.sign * (fixed * D - s.notional * std::exp(-log_b[reset]));
    }
    return v;
}

}  // namespace detail_hjm

// EPE*/ENE* nas datas t_0..t_{last-1}, caminho a caminho. Também mede o tempo só da
// simulação (uma passada sem precificar), para separar simulação de precificação.
template <class Model>
NsExposure ns_exposure(const Model& m, const std::vector<GridSwap>& ns, std::size_t n_paths, std::uint64_t seed,
                       BondMode mode = BondMode::Prefix, bool time_sim = false) {
    std::size_t last = 0;
    for (const auto& s : ns) last = std::max(last, s.maturity());
    if (last > m.n_tenors()) throw std::invalid_argument("ns_exposure: trade alem do horizonte do modelo");
    const std::size_t K = m.factors();
    NsExposure r;
    r.n_paths = n_paths;
    std::vector<double> s1(last, 0.0), s2(last, 0.0), sn(last, 0.0), z(K * last), cum, lb(last, 0.0);
    const PathRng rng(seed);
    using clock = std::chrono::steady_clock;
    if (time_sim) {
        const auto t0 = clock::now();
        double sink = 0.0;
        for (std::size_t n = 0; n < n_paths; ++n) {
            rng.gaussians(n, z);
            auto p = m.start();
            for (std::size_t i = 1; i < last; ++i) m.step(p, &z[(i - 1) * K]);
            sink += p.log_b;
        }
        r.sim_seconds = std::chrono::duration<double>(clock::now() - t0).count();
        volatile double keep = sink;  // impede o compilador de remover o laço
        (void)keep;
    }
    const auto t0 = clock::now();
    for (std::size_t n = 0; n < n_paths; ++n) {
        rng.gaussians(n, z);
        auto p = m.start();
        for (std::size_t i = 0; i < last; ++i) {
            if (i > 0) m.step(p, &z[(i - 1) * K]);
            lb[i] = p.log_b;
            const double dv = detail_hjm::ns_disc_mtm(m, p, ns, mode, cum, lb);
            const double pos = std::max(dv, 0.0);
            s1[i] += pos;
            s2[i] += pos * pos;
            sn[i] += std::max(-dv, 0.0);
        }
    }
    r.total_seconds = std::chrono::duration<double>(clock::now() - t0).count();
    const double N = static_cast<double>(n_paths);
    for (std::size_t i = 0; i < last; ++i) {
        const double mean = s1[i] / N;
        r.t.push_back(i * m.h());
        r.epe.push_back(mean);
        r.ene.push_back(sn[i] / N);
        r.epe_se.push_back(std::sqrt(std::max(s2[i] / N - mean * mean, 0.0) / (N - 1.0)));
    }
    return r;
}

// EPE* exata de UM DI x Pré bullet recebendo pré (lognormal): fórmula de hjm.hpp com a variância multifator
inline double hjm_epe_bullet_exact(const ForwardVols& v, const std::vector<double>& f0, const GridSwap& s,
                                   std::size_t n) {
    const std::size_t K = s.maturity();
    double sum = 0.0;
    for (std::size_t j = 0; j < K; ++j) sum += f0[j];
    const double F = s.a[0] * std::exp(-v.h * sum) / s.notional;
    const double var = hjm_discounted_bond_logvar(v, n, K);
    if (var <= 0.0) return s.notional * std::max(F - 1.0, 0.0);
    const double d1 = (std::log(F) + 0.5 * var) / std::sqrt(var);
    return s.notional * (F * aad::normal_cdf(d1) - aad::normal_cdf(d1 - std::sqrt(var)));
}

// CVA unilateral com hazard por faixas (lam[b] em [edges[b-1], edges[b])), regra do ponto da esquerda:
//   CVA = LGD sum_i EPE*(t_i) (Q(t_i) - Q(t_{i+1}))
inline double survival_buckets(double t, const std::vector<double>& edges, const std::vector<double>& lam) {
    double I = 0.0, prev = 0.0;
    for (std::size_t b = 0; b < lam.size(); ++b) {
        const double e = b + 1 < lam.size() ? edges[b] : std::numeric_limits<double>::infinity();
        I += lam[b] * (std::min(t, e) - prev);
        if (t <= e) break;
        prev = e;
    }
    return std::exp(-I);
}

inline double cva_from_profile(const NsExposure& e, double lgd, const std::vector<double>& edges,
                               const std::vector<double>& lam, double h) {
    double c = 0.0;
    for (std::size_t i = 0; i < e.t.size(); ++i)
        c += e.epe[i] * (survival_buckets(e.t[i], edges, lam) - survival_buckets(e.t[i] + h, edges, lam));
    return lgd * c;
}

// FVA simétrico simples (sem colateral): sum_i [EPE* s_b - ENE* s_l] Q(t_i) h, spreads por faixa
inline double fva_from_profile(const NsExposure& e, const std::vector<double>& edges, const std::vector<double>& sb,
                               const std::vector<double>& sl, const std::vector<double>& lam, double h) {
    double f = 0.0;
    for (std::size_t i = 0; i < e.t.size(); ++i) {
        std::size_t b = 0;
        while (b + 1 < sb.size() && e.t[i] >= edges[b]) ++b;
        f += (e.epe[i] * sb[b] - e.ene[i] * sl[b]) * survival_buckets(e.t[i], edges, lam) * h;
    }
    return f;
}

}  // namespace qf::xa
