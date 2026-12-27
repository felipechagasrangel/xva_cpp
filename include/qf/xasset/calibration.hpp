#pragma once
// =============================================================================
//  Calibração: as duas vias
// =============================================================================
//
//   HISTÓRICA (PFE, medida real)          IMPLÍCITA (XVA, medida neutra ao risco)
//   ----------------------------          -------------------------------------
//   estimate_historical(série):           calibrate_hw_implied(cotações):
//     vol do spot = desvio de dln S         (a, sigma) do HW que reproduzem as
//     (a, sigma) do HW pelo desvio de        vols normais de caplets / IDI
//       dz(T) em cada vértice               bootstrap_spot_vol(cotações):
//     correlação dos choques                 vol por faixa que reproduz a vol
//     drift (mu) e o seu erro padrão         implícita ATM, COM juros estocásticos
//
//   calibrate_two_ways junta tudo: devolve um Market para PFE e outro para XVA,
//   e diz de onde veio cada número (fatores sem vol implícita caem na histórica).
//
// Ver docs/conceitos/calibracao_e_medidas.md para as derivações.

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "qf/xasset/data.hpp"
#include "qf/xasset/linalg.hpp"
#include "qf/xasset/market.hpp"

namespace qf::xa {

inline double hw_B(double a, double t) { return (1.0 - std::exp(-a * t)) / a; }

// Var[ int_0^t x ] no HW (mesma fórmula do gerador)
inline double hw_V(double a, double s, double t) {
    const double B = hw_B(a, t);
    return s * s / (a * a) * (t - 2.0 * B + (1.0 - std::exp(-2.0 * a * t)) / (2.0 * a));
}

// =============================================================================
//  Via histórica
// =============================================================================
struct HistCurveFit {
    std::string name;
    std::vector<double> tenors;
    std::vector<double> obs_vol;    // desvio anualizado de dz(T), unidade de taxa contínua
    std::vector<double> model_vol;  // sigma * B(a,T)/T
    double a = 0.0, sigma = 0.0;
};

struct HistSpotFit {
    std::string name;
    double vol = 0.0;    // desvio anualizado de d ln S
    double mu = 0.0;     // drift aritmético estimado: E[dS/S]/dt
    double mu_se = 0.0;  // erro padrão de mu
};

struct HistoricalEstimate {
    std::size_t n_obs = 0;
    double years = 0.0;
    std::vector<HistCurveFit> curves;
    std::vector<HistSpotFit> spots;
    std::vector<std::vector<double>> corr;  // choques dos brownianos [curvas..., spots...]
    double shrinkage = 0.0;                 // quanto foi preciso puxar para a identidade
    std::vector<std::vector<double>> shocks;  // [driver][obs], choque / sqrt(dt)
};

namespace detail_cal {

inline double mean(const std::vector<double>& v) {
    double s = 0.0;
    for (double x : v) s += x;
    return s / static_cast<double>(v.size());
}
inline double stdev(const std::vector<double>& v) {
    const double m = mean(v);
    double s = 0.0;
    for (double x : v) s += (x - m) * (x - m);
    return std::sqrt(s / static_cast<double>(v.size() - 1));
}
inline double correlation(const std::vector<double>& a, const std::vector<double>& b) {
    const double ma = mean(a), mb = mean(b);
    double sab = 0.0, saa = 0.0, sbb = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        sab += (a[i] - ma) * (b[i] - mb);
        saa += (a[i] - ma) * (a[i] - ma);
        sbb += (b[i] - mb) * (b[i] - mb);
    }
    return sab / std::sqrt(saa * sbb);
}
inline bool is_positive_definite(const std::vector<std::vector<double>>& c) {
    const std::size_t n = c.size();
    std::vector<double> A(n * n);
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = 0; j < n; ++j) A[i * n + j] = c[i][j];
    try {
        cholesky(A, n);
        return true;
    } catch (const std::domain_error&) {
        return false;
    }
}

// Ajuste de (a, sigma) a vols por prazo  obs_i ~ sigma * h(a, x_i).
// Para cada a, sigma tem fórmula fechada (mínimos quadrados lineares);
// a é escolhido por busca numa grade logarítmica.
template <class H>
std::pair<double, double> fit_a_sigma(const std::vector<double>& obs, H&& h, double a_fixed) {
    double best_a = a_fixed, best_s = 0.0, best_err = std::numeric_limits<double>::max();
    const int n = a_fixed > 0.0 ? 1 : 800;
    for (int g = 0; g < n; ++g) {
        const double a = a_fixed > 0.0 ? a_fixed : 0.005 * std::pow(3.0 / 0.005, g / (n - 1.0));
        double shh = 0.0, soh = 0.0;
        for (std::size_t i = 0; i < obs.size(); ++i) {
            const double hi = h(a, i);
            shh += hi * hi;
            soh += obs[i] * hi;
        }
        const double s = soh / shh;
        double err = 0.0;
        for (std::size_t i = 0; i < obs.size(); ++i) {
            const double r = obs[i] - s * h(a, i);
            err += r * r;
        }
        if (err < best_err) best_err = err, best_a = a, best_s = s;
    }
    return {best_a, best_s};
}

}  // namespace detail_cal

// Estima a dinâmica histórica a partir das linhas [first, last] da série.
//
// Curvas: no HW 1F,  z(t, T) = A(T)/T + [B(T)/T] x(t),  então
//            dz(T) = [B(a,T)/T] dx       ->  desvio(dz(T)) = sigma * B(a,T)/T * sqrt(dt)
//         Um vértice só não separa a de sigma; vários vértices sim: a curva
//         de vol por prazo cai com T na velocidade dada por a.
//         O choque do fator do HW em cada data é a projeção de dz(T) em B(T)/T:
//            dx_hat = sum_T g_T dz_T / sum_T g_T^2,   g_T = B(a,T)/T
// Spots:  vol = desvio(d ln S)/sqrt(dt);  mu = média(d ln S)/dt + vol^2/2.
inline HistoricalEstimate estimate_historical(const History& h, const Layout& L, std::size_t first = 0,
                                              std::size_t last = std::numeric_limits<std::size_t>::max()) {
    using namespace detail_cal;
    last = std::min(last, h.size() - 1);
    if (last <= first + 2) throw std::invalid_argument("estimate_historical: poucas observacoes");
    HistoricalEstimate e;
    e.n_obs = last - first;
    std::vector<double> dts;
    for (std::size_t i = first + 1; i <= last; ++i) {
        dts.push_back(h.dt(i));
        e.years += h.dt(i);
    }

    for (const auto& c : L.curves) {
        HistCurveFit fit;
        fit.name = c.name;
        fit.tenors = c.pillars;
        std::vector<std::vector<double>> u(c.pillars.size());  // dz/sqrt(dt) por vértice
        for (std::size_t p = 0; p < c.pillars.size(); ++p) {
            const double T = c.pillars[p];
            const std::size_t col = h.col(c.column(T));
            for (std::size_t i = first + 1; i <= last; ++i) {
                const double z1 = to_continuous(h.rows[i][col], T, c.comp);
                const double z0 = to_continuous(h.rows[i - 1][col], T, c.comp);
                u[p].push_back((z1 - z0) / std::sqrt(dts[i - first - 1]));
            }
            fit.obs_vol.push_back(stdev(u[p]));
        }
        const auto [a, s] = fit_a_sigma(fit.obs_vol, [&](double aa, std::size_t i) {
            return hw_B(aa, c.pillars[i]) / c.pillars[i];
        }, 0.0);
        fit.a = a;
        fit.sigma = s;
        for (double T : c.pillars) fit.model_vol.push_back(s * hw_B(a, T) / T);

        std::vector<double> w(e.n_obs, 0.0);
        double gg = 0.0;
        for (double T : c.pillars) gg += std::pow(hw_B(a, T) / T, 2);
        for (std::size_t p = 0; p < c.pillars.size(); ++p) {
            const double g = hw_B(a, c.pillars[p]) / c.pillars[p];
            for (std::size_t i = 0; i < e.n_obs; ++i) w[i] += g * u[p][i] / gg;
        }
        e.shocks.push_back(std::move(w));
        e.curves.push_back(std::move(fit));
    }

    for (const auto& s : L.spots) {
        HistSpotFit fit;
        fit.name = s.name;
        const std::size_t col = h.col(s.column);
        std::vector<double> u;
        double sum_log = 0.0;
        for (std::size_t i = first + 1; i <= last; ++i) {
            const double r = std::log(h.rows[i][col] / h.rows[i - 1][col]);
            sum_log += r;
            u.push_back(r / std::sqrt(dts[i - first - 1]));
        }
        fit.vol = stdev(u);
        fit.mu = sum_log / e.years + 0.5 * fit.vol * fit.vol;
        fit.mu_se = fit.vol / std::sqrt(e.years);
        e.shocks.push_back(std::move(u));
        e.spots.push_back(fit);
    }

    const std::size_t d = e.shocks.size();
    std::vector<std::vector<double>> c(d, std::vector<double>(d, 1.0));
    for (std::size_t i = 0; i < d; ++i)
        for (std::size_t j = i + 1; j < d; ++j) c[i][j] = c[j][i] = correlation(e.shocks[i], e.shocks[j]);
    // Correlação amostral pode sair não positiva definida (poucas observações,
    // séries quase colineares). Correção simples: puxar para a identidade.
    double lambda = 0.0;
    auto shrunk = c;
    while (!is_positive_definite(shrunk)) {
        lambda += 0.02;
        for (std::size_t i = 0; i < d; ++i)
            for (std::size_t j = 0; j < d; ++j) shrunk[i][j] = i == j ? 1.0 : (1.0 - lambda) * c[i][j];
    }
    e.corr = shrunk;
    e.shrinkage = lambda;
    return e;
}

// =============================================================================
//  Via implícita
// =============================================================================

// Vol normal ATM, no HW, da taxa forward contínua F(t; T, T+d):
//   dF = sigma * e^{-a(T-t)} * B(d)/d * dW
//   vol_N^2 * T = sigma^2 (B(d)/d)^2 (1 - e^{-2aT}) / (2a)
inline double hw_normal_vol(double a, double sigma, double expiry, double tenor) {
    return sigma * hw_B(a, tenor) / tenor * std::sqrt((1.0 - std::exp(-2.0 * a * expiry)) / (2.0 * a * expiry));
}

struct HwFit {
    double a = 0.0, sigma = 0.0, rmse = 0.0;
};

// a_fixed > 0: calibra só sigma. a_fixed = 0: calibra a e sigma (precisa de
// vencimentos diferentes: é o decaimento da vol com o vencimento que mede a).
inline HwFit calibrate_hw_implied(const std::vector<RateVolQuote>& q, double a_fixed = 0.0) {
    if (q.empty()) throw std::invalid_argument("calibrate_hw_implied: sem cotacoes");
    std::vector<double> obs;
    for (const auto& x : q) obs.push_back(x.vol);
    const auto [a, s] = detail_cal::fit_a_sigma(obs, [&](double aa, std::size_t i) {
        return hw_normal_vol(aa, 1.0, q[i].expiry, q[i].tenor);
    }, a_fixed);
    HwFit f{a, s, 0.0};
    for (const auto& x : q) f.rmse += std::pow(x.vol - hw_normal_vol(a, s, x.expiry, x.tenor), 2);
    f.rmse = std::sqrt(f.rmse / static_cast<double>(q.size()));
    return f;
}

// Var[ln S(T)] no modelo, com a vol do spot por faixa (times, vols).
//
//   ln S(T) = determinístico + c_d I_dom(T) - c_f I_for(T) + int_0^T vol(s) dW_S
//   c_d = 1 se o drift usa r_dom (RateDifferential, Carry); c_f = 1 se usa r_for.
//
//   Var = c_d V_d(T) + c_f V_f(T) - 2 c_d c_f Cov(I_d, I_f)
//       + int vol^2 + 2 int vol(s) [c_d rho_dS sig_d B_d(T-s) - c_f rho_fS sig_f B_f(T-s)] ds
//
// Os drifts (quanto, mu, theta) não mudam a variância: só a média.
inline double model_log_variance(const Market& m, std::size_t spot, double T, const std::vector<double>& times,
                                 const std::vector<double>& vols) {
    const SpotFactor& s = m.spots.at(spot);
    const std::size_t R = m.n_rates();
    const DriftMode md = s.mode();
    const double cd = md == DriftMode::Constant ? 0.0 : 1.0;
    const double cf = md == DriftMode::RateDifferential ? 1.0 : 0.0;
    const int f = md == DriftMode::RateDifferential ? s.foreign : 0;
    const RateFactor& rd = m.rates[0];
    const RateFactor& rf = m.rates[f];

    double var = cd * hw_V(rd.a, rd.sigma, T);
    if (cf > 0.0) {
        var += hw_V(rf.a, rf.sigma, T);
        const double cov = m.corr[0][f] * rd.sigma * rf.sigma / (rd.a * rf.a) *
                           (T - hw_B(rd.a, T) - hw_B(rf.a, T) + hw_B(rd.a + rf.a, T));
        var -= 2.0 * cov;
    }
    // int_{u0}^{u1} B_a(T - s) ds
    auto J = [T](double a, double u0, double u1) {
        return ((u1 - u0) - (std::exp(-a * (T - u1)) - std::exp(-a * (T - u0))) / a) / a;
    };
    double u0 = 0.0;
    for (std::size_t i = 0; i < vols.size() && u0 < T; ++i) {
        const double u1 = (i + 1 == vols.size()) ? T : std::min(times[i], T);
        if (u1 <= u0) continue;
        const double v = vols[i];
        var += v * v * (u1 - u0);
        var += 2.0 * v * cd * m.corr[0][R + spot] * rd.sigma * J(rd.a, u0, u1);
        if (cf > 0.0) var -= 2.0 * v * m.corr[f][R + spot] * rf.sigma * J(rf.a, u0, u1);
        u0 = u1;
    }
    return var;
}

// Bootstrap da vol do spot por faixa a partir de vols implícitas ATM:
//   encontra vol_1, ..., vol_n tais que Var_modelo[ln S(T_i)] = vol_imp(T_i)^2 T_i.
// Com juros estocásticos, parte da variância de ln S vem dos próprios juros,
// então a vol do spot no modelo NÃO é a vol implícita (ver docs/conceitos/calibracao_e_medidas.md).
// Cada faixa nova entra na variância como  D v^2 + 2 b v + (resto),  uma
// equação do segundo grau em v.
inline void bootstrap_spot_vol(Market& m, std::size_t spot, std::vector<SpotVolQuote> q) {
    if (q.empty()) throw std::invalid_argument("bootstrap_spot_vol: sem cotacoes");
    std::sort(q.begin(), q.end(), [](const auto& x, const auto& y) { return x.expiry < y.expiry; });
    std::vector<double> times, vols;
    for (std::size_t i = 0; i < q.size(); ++i) {
        const double T = q[i].expiry;
        const double target = q[i].vol * q[i].vol * T;
        times.push_back(T);
        // Var(v) é quadrática em v: avalia em 0, 1 e -1 para achar os coeficientes
        auto var_with = [&](double v) {
            auto vv = vols;
            vv.push_back(v);
            return model_log_variance(m, spot, T, times, vv);
        };
        const double c0 = var_with(0.0) - target;
        const double p = var_with(1.0), n = var_with(-1.0);
        const double A = 0.5 * (p + n) - var_with(0.0);  // = comprimento da faixa
        const double b = 0.5 * (p - n);                   // = 2 * (termo cruzado)
        const double disc = b * b - 4.0 * A * c0;
        if (disc < 0.0)
            throw std::domain_error("bootstrap_spot_vol: vol implicita de " + m.spots[spot].name + " em " +
                                    std::to_string(T) + " inconsistente com as anteriores (variancia a termo negativa)");
        const double v = (-b + std::sqrt(disc)) / (2.0 * A);
        if (!(v > 0.0)) throw std::domain_error("bootstrap_spot_vol: vol de faixa nao positiva em " + m.spots[spot].name);
        vols.push_back(v);
    }
    m.spots[spot].vol_times = times;
    m.spots[spot].vol_term = vols;
}

// =============================================================================
//  As duas vias juntas
// =============================================================================
enum class PfeDrift {
    RateDifferential,  // drift r_dom - r_for (a curva a termo), mu = 0
    Zero,              // spots com drift zero (E[S(t)] = S0), juros com theta = 0
    Historical,        // spots com o mu estimado da série (ver o erro padrão!)
};

struct TwoWayCalibration {
    Market pfe;                        // medida real, dinâmica histórica
    Market xva;                        // neutra ao risco, implícita onde houver cotação
    HistoricalEstimate hist;
    std::vector<std::string> sources;  // de onde veio cada parâmetro do XVA
};

inline void apply_historical(Market& m, const HistoricalEstimate& e) {
    for (std::size_t k = 0; k < m.n_rates(); ++k) {
        m.rates[k].a = e.curves[k].a;
        m.rates[k].sigma = e.curves[k].sigma;
    }
    for (std::size_t s = 0; s < m.n_spots(); ++s) {
        m.spots[s].vol = e.spots[s].vol;
        m.spots[s].vol_times.clear();
        m.spots[s].vol_term.clear();
    }
    m.corr = e.corr;
}

// pfe_drift: um por spot (ou um só para todos; vazio = RateDifferential em todos).
// A escolha é POR FATOR: drift zero é razoável para câmbio e commodity, mas não
// para um índice de inflação, que tem tendência forte e bem estimada.
inline TwoWayCalibration calibrate_two_ways(const History& h, const Layout& L, const ImpliedQuotes& q,
                                            std::vector<PfeDrift> pfe_drift = {},
                                            std::size_t row = std::numeric_limits<std::size_t>::max()) {
    row = std::min(row, h.size() - 1);
    if (pfe_drift.empty()) pfe_drift.assign(L.spots.size(), PfeDrift::RateDifferential);
    if (pfe_drift.size() == 1) pfe_drift.assign(L.spots.size(), pfe_drift[0]);
    if (pfe_drift.size() != L.spots.size()) throw std::invalid_argument("calibrate_two_ways: um PfeDrift por spot");
    TwoWayCalibration c;
    c.hist = estimate_historical(h, L, 0, row);
    const Market base = market_from_history(h, row, L);

    // ---- PFE: medida real, tudo histórico -----------------------------------
    c.pfe = base;
    c.pfe.measure = Measure::RealWorld;
    apply_historical(c.pfe, c.hist);
    for (std::size_t s = 0; s < c.pfe.n_spots(); ++s) {
        SpotFactor& f = c.pfe.spots[s];
        if (pfe_drift[s] == PfeDrift::RateDifferential) continue;
        f.drift = DriftMode::Constant;
        f.foreign = -1;
        f.mu = pfe_drift[s] == PfeDrift::Historical ? c.hist.spots[s].mu : 0.0;
    }

    // ---- XVA: neutra ao risco, implícita onde houver ------------------------
    c.xva = base;
    c.xva.measure = Measure::RiskNeutral;
    apply_historical(c.xva, c.hist);  // fallback
    for (std::size_t k = 0; k < c.xva.n_rates(); ++k) {
        RateFactor& r = c.xva.rates[k];
        const auto qs = q.rates_of(r.name);
        if (qs.empty()) {
            c.sources.push_back(r.name + ": a e sigma HISTORICOS (sem vol implicita)");
            continue;
        }
        bool many_expiries = false;
        for (const auto& x : qs) many_expiries |= std::fabs(x.expiry - qs[0].expiry) > 1e-9;
        const HwFit fit = calibrate_hw_implied(qs, many_expiries ? 0.0 : r.a);
        r.a = fit.a;
        r.sigma = fit.sigma;
        char buf[200];
        std::snprintf(buf, sizeof(buf), "%s: a e sigma IMPLICITOS (%zu cotacoes, erro rms %.1f bp)%s", r.name.c_str(),
                      qs.size(), fit.rmse * 1e4, many_expiries ? "" : "; a historico");
        c.sources.push_back(buf);
    }
    for (std::size_t s = 0; s < c.xva.n_spots(); ++s) {
        const auto qs = q.spots_of(c.xva.spots[s].name);
        if (qs.empty()) {
            c.sources.push_back(c.xva.spots[s].name + ": vol HISTORICA (sem vol implicita)");
            continue;
        }
        bootstrap_spot_vol(c.xva, s, qs);
        c.sources.push_back(c.xva.spots[s].name + ": vol IMPLICITA por faixa (" + std::to_string(qs.size()) +
                            " vencimentos, bootstrap com juros estocasticos)");
    }
    c.sources.push_back("correlacoes: HISTORICAS nas duas vias (nao ha mercado liquido de correlacao)");
    c.pfe.validate();
    c.xva.validate();
    return c;
}

}  // namespace qf::xa
