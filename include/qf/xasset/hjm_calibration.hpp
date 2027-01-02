#pragma once
// =============================================================================
//  Calibração do Monte Carlo HJM de generic_mc.hpp (docs/conceitos/calibracao_hjm.md)
// =============================================================================
//
//   parâmetro do motor               de onde sai
//   -------------------------------  ---------------------------------------------------------
//   f0 (curvas), S0                  mercado do dia: já vêm prontos, não são calibrados
//   vol[k][d], formato dos fatores   PCA das variações das forwards            estimate_history
//   correlação entre os fatores      história, com correção para ser válida    estimate_history
//   nível da vol por tenor           opções de juros (IDI, caplet, swaption)   calibrate_implied
//   vol do câmbio e do índice        opções de câmbio, descontados os juros    calibrate_implied
//   kappa, theta, sigma, rho do CIR  série de hazard da contraparte            estimate_cir
//   hazard por prazo                 CDS ou spread de título: credit.hpp (bootstrap_cds)
//   drift                            não se calibra: sai da vol, por não arbitragem
//
//   HistoryFit h = estimate_history(load_history("historia.csv"), brl_history(), M);
//   GenericMarket pfe = with_history(m, h);                     // medida real: vol histórica
//   ImpliedFit x = calibrate_implied(pfe, quotes);              // medida neutra: x.market
//   auto v = quote_vegas(pfe, quotes, resultado.vcva);          // vega por cotação
//
// O NÍVEL. A vol calibrada é s[k][d] = g(d) hist[k][d], com g > 0 linear entre nós, um nó no meio do trecho de
// tenor que cada cotação acrescenta. O mesmo g multiplica todos os fatores do tenor d, então a correlação ENTRE TENORS continua a da história:
// opção de uma taxa só não informa correlação.
//
// AS FÓRMULAS são as do esquema do motor (passo e balde h), não o limite contínuo. No passo l, a forward do balde j
// recebe raiz(h) sum_k s[k][j - l] W_k. Para a taxa contínua média dos baldes [e, e+n), fixada em T = e h:
//     vol_N^2 T = h sum_{l<e} | (1/n) sum_{j=e}^{e+n-1} s[.][j - l] |^2
// e para o ativo, com S_d = s[1] + ... + s[d] das curvas doméstica e estrangeira:
//     vol^2 T   = h sum_{l<e} | h S_dom[e-1-l] - h S_for[e-1-l] + sigma_l e_X |^2        sigma_l: vol da faixa do passo l
// (norma na correlação dos fatores). As duas são exatas para o motor na grade mensal.

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "qf/xasset/data.hpp"
#include "qf/xasset/hjm_mf.hpp"
#include "qf/xasset/swap.hpp"

namespace qf::xa::gmc {

// =============================================================================
//  1. História
// =============================================================================
struct CurveHistory {
    std::string name;      // nome da curva no GenericMarket
    std::string prefix;    // colunas prefixo + prazo em anos: PRE_0.25, PRE_0.5, ...
    Compounding comp = Compounding::Exp252;
    std::size_t factors = 3;
    double min_tenor = 0.0;       // ignora vértices mais curtos (dado ruim)
    bool forwards = false;        // true: a coluna já é a forward contínua do período que TERMINA nesse prazo
};
struct ScalarHistory {
    std::string name, column;
};
struct HistorySpec {
    std::vector<CurveHistory> curves;
    std::vector<ScalarHistory> scalars;
};
// data/market_history.csv. DAP sem 1 e 2 anos: poucos títulos, e a forward amplifica o ruído
inline HistorySpec brl_history() {
    return {{{"DI", "PRE_", Compounding::Exp252, 3, 0.0, false},
             {"DAP", "REAL_", Compounding::Exp252, 2, 3.0, false},
             {"USD", "USD_", Compounding::Linear360, 2, 0.0, false}},
            {{"USDBRL", "PTAX"}, {"IPCA", "IPCA_IDX"}}};
}

struct HistoryOptions {
    double obs_per_year = 0.0;  // 0: conta as datas. 12 (mensal) ou 252 (diária) fixam a anualização
    double half_life = 0.0;     // anos: a observação dessa idade pesa a metade. 0: pesos iguais
    std::string from, to;       // janela, em datas ISO (vazio: tudo)
};

struct HistoryFit {
    std::string from, to;
    std::size_t n_obs = 0;
    double n_eff = 0.0;                              // 1 / soma dos pesos^2
    double obs_per_year = 0.0;
    std::vector<std::string> curves;
    std::vector<std::vector<std::vector<double>>> vol;  // [curva][fator][tenor], anualizada
    std::vector<std::vector<double>> explained;         // [curva][fator] fração da variância
    std::vector<std::string> scalars;
    std::vector<double> scalar_vol;
    std::vector<std::string> names;                  // fatores: DI#0, ..., USDBRL
    std::vector<double> corr;                        // [n x n], em ordem de names
    double corr_fix = 0.0;                           // maior mudança para a matriz ficar válida (0: não precisou)
    std::vector<std::vector<double>> shocks;         // [fator][observação], por raiz de ano
    double vol_se() const { return 1.0 / std::sqrt(2.0 * (n_eff - 1.0)); }  // erro padrão RELATIVO de cada vol
};

namespace detail_cal_hjm {

// Matriz de correlação válida mais simples: corta os autovalores abaixo de `floor` e volta a diagonal para 1.
inline double repair_correlation(std::vector<double>& c, std::size_t n, double floor = 1e-6) {
    std::vector<std::vector<double>> A(n, std::vector<double>(n)), V;
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = 0; j < n; ++j) A[i][j] = c[i * n + j];
    std::vector<double> lam;
    sym_eigen(A, lam, V);
    if (lam.back() >= floor) return 0.0;
    std::vector<double> B(n * n, 0.0);
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = 0; j < n; ++j)
            for (std::size_t k = 0; k < n; ++k) B[i * n + j] += V[i][k] * std::max(lam[k], floor) * V[j][k];
    double worst = 0.0;
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = 0; j < i; ++j) {
            const double r = B[i * n + j] / std::sqrt(B[i * n + i] * B[j * n + j]);
            worst = std::max(worst, std::fabs(r - c[i * n + j]));
            c[i * n + j] = c[j * n + i] = r;
        }
    return worst;
}

// Mínimos quadrados não lineares (Levenberg-Marquardt), jacobiana por diferença central. Poucos parâmetros.
inline std::vector<double> least_squares(const std::function<std::vector<double>(const std::vector<double>&)>& f, std::vector<double> x) {
    auto norm2 = [](const std::vector<double>& r) { double s = 0.0; for (double v : r) s += v * v; return s; };
    const std::size_t n = x.size();
    std::vector<double> r = f(x);
    double err = norm2(r), damp = 1e-6;
    for (int it = 0; it < 300 && err > 1e-28; ++it) {
        std::vector<std::vector<double>> J(n);
        for (std::size_t p = 0; p < n; ++p) {
            auto up = x, dn = x;
            up[p] += 1e-5, dn[p] -= 1e-5;
            const auto a = f(up), b = f(dn);
            for (std::size_t i = 0; i < a.size(); ++i) J[p].push_back((a[i] - b[i]) / 2e-5);
        }
        std::vector<double> A(n * n, 0.0), g(n, 0.0);
        for (std::size_t p = 0; p < n; ++p) {
            for (std::size_t i = 0; i < r.size(); ++i) g[p] -= J[p][i] * r[i];
            for (std::size_t q = 0; q < n; ++q)
                for (std::size_t i = 0; i < r.size(); ++i) A[p * n + q] += J[p][i] * J[q][i];
        }
        bool moved = false;
        double size = 0.0;
        for (; damp < 1e12; damp *= 10.0) {
            auto B = A;
            for (std::size_t p = 0; p < n; ++p) B[p * n + p] += damp * A[p * n + p] + 1e-16;
            const auto L = cholesky(B, n);
            std::vector<double> d = g;
            for (std::size_t p = 0; p < n; ++p) {
                for (std::size_t q = 0; q < p; ++q) d[p] -= L[p * n + q] * d[q];
                d[p] /= L[p * n + p];
            }
            for (std::size_t p = n; p-- > 0;) {
                for (std::size_t q = p + 1; q < n; ++q) d[p] -= L[q * n + p] * d[q];
                d[p] /= L[p * n + p];
            }
            auto y = x;
            size = 0.0;
            for (std::size_t p = 0; p < n; ++p) d[p] = std::clamp(d[p], -1.0, 1.0), y[p] += d[p], size = std::max(size, std::fabs(d[p]));
            auto ry = f(y);
            const double ey = norm2(ry);
            if (ey <= err) {
                x = std::move(y), r = std::move(ry), err = ey, damp = std::max(damp * 0.1, 1e-14), moved = true;
                break;
            }
            if (size < 1e-13) break;
        }
        if (!moved || size < 1e-13) break;
    }
    return x;
}

}  // namespace detail_cal_hjm

// PCA de cada curva e correlação de todos os fatores. M: número de tenors mensais do motor.
//  - a forward de cada intervalo entre vértices é constante; a covariância é a das variações dessas forwards
//  - o fator k é o autovetor k; a vol dele em cada tenor é interpolada entre os meios dos intervalos, flat fora
//  - a série do fator (o choque de cada data) é a projeção da variação da curva no autovetor
inline HistoryFit estimate_history(const History& h, const HistorySpec& spec, std::size_t M, const HistoryOptions& opt = {}, double bucket = 1.0 / 12.0) {
    std::vector<std::size_t> rows;
    for (std::size_t i = 0; i < h.size(); ++i)
        if ((opt.from.empty() || h.dates[i] >= opt.from) && (opt.to.empty() || h.dates[i] <= opt.to)) rows.push_back(i);
    if (rows.size() < 13) throw std::invalid_argument("calibracao: menos de 12 variacoes na janela pedida");
    for (std::size_t i = 1; i < rows.size(); ++i)
        if (!(iso_to_days(h.dates[rows[i]]) > iso_to_days(h.dates[rows[i - 1]]))) throw std::invalid_argument("calibracao: datas fora de ordem em " + h.dates[rows[i]]);
    HistoryFit o;
    o.from = h.dates[rows.front()], o.to = h.dates[rows.back()];
    const std::size_t N = o.n_obs = rows.size() - 1;
    const long last_day = iso_to_days(o.to);
    o.obs_per_year = opt.obs_per_year > 0.0 ? opt.obs_per_year : 365.25 * double(N) / double(last_day - iso_to_days(o.from));

    std::vector<double> w(N, 1.0 / double(N));
    if (opt.half_life > 0.0) {
        double s = 0.0;
        for (std::size_t i = 0; i < N; ++i) s += w[i] = std::exp2(-double(last_day - iso_to_days(h.dates[rows[i + 1]])) / (365.25 * opt.half_life));
        for (double& x : w) x /= s;
    }
    double w2 = 0.0;
    for (double x : w) w2 += x * x;
    o.n_eff = 1.0 / w2;
    if (o.n_eff < 6.0) throw std::invalid_argument("calibracao: meia-vida curta demais, sobram menos de 6 observacoes efetivas");
    const double unbias = 1.0 / (1.0 - w2), ann = std::sqrt(o.obs_per_year);
    auto center = [&](std::vector<double>& x) {
        double m = 0.0;
        for (std::size_t i = 0; i < N; ++i) m += w[i] * x[i];
        for (double& v : x) v = (v - m) * ann;
    };
    auto cov = [&](const std::vector<double>& a, const std::vector<double>& b) {
        double s = 0.0;
        for (std::size_t i = 0; i < N; ++i) s += w[i] * a[i] * b[i];
        return s * unbias;
    };

    for (const auto& c : spec.curves) {
        std::vector<std::pair<double, std::size_t>> pil;
        for (std::size_t j = 0; j < h.columns.size(); ++j) {
            const std::string& n = h.columns[j];
            if (n.size() <= c.prefix.size() || n.compare(0, c.prefix.size(), c.prefix) != 0) continue;
            std::size_t used = 0;
            double t = 0.0;
            try { t = std::stod(n.substr(c.prefix.size()), &used); } catch (const std::exception&) { continue; }
            if (used == n.size() - c.prefix.size() && t > 0.0 && t >= c.min_tenor) pil.push_back({t, j});
        }
        std::sort(pil.begin(), pil.end());
        const std::size_t P = pil.size();
        if (c.factors == 0 || P < c.factors) throw std::invalid_argument("calibracao: curva " + c.name + " com " + std::to_string(P) + " vertices para " + std::to_string(c.factors) + " fatores");
        std::vector<std::vector<double>> d(P, std::vector<double>(N));
        auto forward = [&](std::size_t row) {
            std::vector<double> f(P);
            double t0 = 0.0, y0 = 0.0;
            for (std::size_t p = 0; p < P; ++p) {
                const double x = h.rows[row][pil[p].second], t = pil[p].first;
                if (!std::isfinite(x)) throw std::invalid_argument("calibracao: dado invalido em " + h.dates[row] + ", " + h.columns[pil[p].second]);
                if (c.forwards) { f[p] = x; continue; }
                const double y = to_continuous(x, t, c.comp) * t;
                f[p] = (y - y0) / (t - t0), t0 = t, y0 = y;
            }
            return f;
        };
        auto prev = forward(rows[0]);
        for (std::size_t i = 0; i < N; ++i) {
            const auto now = forward(rows[i + 1]);
            for (std::size_t p = 0; p < P; ++p) d[p][i] = now[p] - prev[p];
            prev = now;
        }
        for (auto& x : d) center(x);
        std::vector<std::vector<double>> C(P, std::vector<double>(P)), V;
        double tot = 0.0;
        for (std::size_t i = 0; i < P; ++i) {
            for (std::size_t j = 0; j < P; ++j) C[i][j] = cov(d[i], d[j]);
            tot += C[i][i];
        }
        std::vector<double> lam, mid;
        sym_eigen(C, lam, V);
        for (std::size_t p = 0; p < P; ++p) mid.push_back(0.5 * ((p ? pil[p - 1].first : 0.0) + pil[p].first));
        o.curves.push_back(c.name);
        auto& vol = o.vol.emplace_back();
        auto& ex = o.explained.emplace_back();
        for (std::size_t k = 0; k < c.factors; ++k) {
            if (!(lam[k] > 1e-12 * lam[0])) throw std::invalid_argument("calibracao: a curva " + c.name + " nao tem " + std::to_string(c.factors) + " fatores nos dados");
            double sum = 0.0;
            for (std::size_t p = 0; p < P; ++p) sum += V[p][k];
            const double sg = (sum >= 0.0 ? 1.0 : -1.0), sl = sg * std::sqrt(lam[k]);
            auto& row = vol.emplace_back(M);
            for (std::size_t b = 0; b < M; ++b) {
                const double t = (b + 0.5) * bucket;
                std::size_t p = 0;
                while (p < P && mid[p] < t) ++p;
                if (p == 0) row[b] = sl * V[0][k];
                else if (p == P) row[b] = sl * V[P - 1][k];
                else row[b] = sl * (V[p - 1][k] + (t - mid[p - 1]) / (mid[p] - mid[p - 1]) * (V[p][k] - V[p - 1][k]));
            }
            ex.push_back(lam[k] / tot);
            auto& s = o.shocks.emplace_back(N, 0.0);
            for (std::size_t i = 0; i < N; ++i)
                for (std::size_t p = 0; p < P; ++p) s[i] += sg * V[p][k] * d[p][i];
            o.names.push_back(c.name + "#" + std::to_string(k));
        }
    }
    for (const auto& s : spec.scalars) {
        const std::size_t j = h.col(s.column);
        std::vector<double> x(N);
        for (std::size_t i = 0; i < N; ++i) {
            const double a = h.rows[rows[i]][j], b = h.rows[rows[i + 1]][j];
            if (!(a > 0.0 && b > 0.0)) throw std::invalid_argument("calibracao: " + s.column + " nao positivo em " + h.dates[rows[i + 1]]);
            x[i] = std::log(b / a);
        }
        center(x);
        o.scalars.push_back(s.name), o.names.push_back(s.name);
        o.scalar_vol.push_back(std::sqrt(cov(x, x)));
        if (!(o.scalar_vol.back() > 0.0)) throw std::invalid_argument("calibracao: " + s.column + " nao varia na janela");
        o.shocks.push_back(std::move(x));
    }
    const std::size_t n = o.names.size();
    o.corr.assign(n * n, 1.0);
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = 0; j < i; ++j)
            o.corr[i * n + j] = o.corr[j * n + i] = cov(o.shocks[i], o.shocks[j]) / std::sqrt(cov(o.shocks[i], o.shocks[i]) * cov(o.shocks[j], o.shocks[j]));
    o.corr_fix = detail_cal_hjm::repair_correlation(o.corr, n);
    return o;
}

// O mercado do dia (f0, S0, drifts, curvas derivadas) com vols e correlações da história.
inline GenericMarket with_history(GenericMarket m, const HistoryFit& h) {
    std::size_t used = 0;
    for (auto& c : m.curves) {
        if (c.derived()) continue;
        const auto it = std::find(h.curves.begin(), h.curves.end(), c.name);
        if (it == h.curves.end()) throw std::invalid_argument("calibracao: sem historia para a curva " + c.name);
        const auto& v = h.vol[static_cast<std::size_t>(it - h.curves.begin())];
        if (v[0].size() < c.f0.size()) throw std::invalid_argument("calibracao: vol mais curta que a curva " + c.name);
        c.vol = v, ++used;
    }
    for (auto& x : m.scalars) {
        const auto it = std::find(h.scalars.begin(), h.scalars.end(), x.name);
        if (it == h.scalars.end()) throw std::invalid_argument("calibracao: sem historia para o ativo " + x.name);
        x.vol = h.scalar_vol[static_cast<std::size_t>(it - h.scalars.begin())], x.vol_shape = {{}, {}}, ++used;
    }
    if (used != h.curves.size() + h.scalars.size()) throw std::invalid_argument("calibracao: a historia tem fatores que o mercado nao tem");
    m.corr = CorrelationData(h.names, h.corr);
    m.vol_source = "historica", m.vol_kept.clear();
    return m;
}

// =============================================================================
//  2. Vols implícitas do modelo (fórmulas exatas na grade mensal)
// =============================================================================
inline std::size_t month_index(double years) { return static_cast<std::size_t>(std::max(0L, std::lround(12.0 * years))); }

// Vol NORMAL da taxa contínua média entre expiry e expiry + tenor. Prazos arredondados para o mês.
inline double model_rate_vol(const GenericMarket& m, std::size_t curve, double expiry, double tenor) {
    const CurveRiskFactors& c = m.curves[m.base_of(curve)];
    const std::size_t e = month_index(expiry), n = month_index(tenor), K = c.vol.size();
    if (e == 0 || n == 0) throw std::invalid_argument("calibracao: vencimento e prazo da opcao de juros de pelo menos 1 mes");
    if (e + n > c.vol.at(0).size()) throw std::invalid_argument("calibracao: opcao em " + c.name + " alem do ultimo tenor da curva");
    std::vector<std::string> own;
    for (std::size_t k = 0; k < K; ++k) own.push_back(c.factor_name(k));
    const auto R = m.corr.submatrix(own);
    std::vector<double> a(K);
    double var = 0.0;
    for (std::size_t l = 0; l < e; ++l) {
        for (std::size_t k = 0; k < K; ++k) {
            a[k] = 0.0;
            for (std::size_t j = e; j < e + n; ++j) a[k] += c.vol[k][j - l];
            a[k] /= double(n);
        }
        for (std::size_t i = 0; i < K; ++i)
            for (std::size_t j = 0; j < K; ++j) var += a[i] * R[i * K + j] * a[j];
    }
    return std::sqrt(var / double(e));
}

// Vol LOGNORMAL do ativo até expiry: a sigma do motor (por prazo, se houver) mais a variância que vem dos juros. `rates_only`: só os juros.
inline double model_spot_vol(const GenericMarket& m, std::size_t scalar, double expiry, bool rates_only = false) {
    const ScalarRiskFactors& x = m.scalars[scalar];
    const std::size_t e = month_index(expiry);
    if (e == 0) throw std::invalid_argument("calibracao: vencimento da opcao de " + x.name + " de pelo menos 1 mes");
    std::vector<std::string> names{x.name};
    std::vector<std::pair<const std::vector<double>*, double>> rows;
    double h = 1.0 / 12.0;
    if (x.drift.rate_differential)
        for (int side = 0; side < 2; ++side) {
            const CurveRiskFactors& c = m.curves[m.base_of(m.curve(side ? x.drift.foreign : x.drift.dom))];
            if (e > c.vol.at(0).size()) throw std::invalid_argument("calibracao: opcao de " + x.name + " alem do ultimo tenor da curva " + c.name);
            h = c.h;
            for (std::size_t k = 0; k < c.vol.size(); ++k) names.push_back(c.factor_name(k)), rows.push_back({&c.vol[k], side ? -h : h});
        }
    const std::size_t n = names.size();
    const auto R = m.corr.submatrix(names);
    std::vector<double> a(n, 0.0);
    double var = 0.0;
    for (std::size_t d = 0; d < e; ++d) {  // d = e - 1 - l: S_d soma os tenors 1..d
        a[0] = rates_only ? 0.0 : x.sigma(x.vol_shape.values.empty() ? 0 : x.vol_shape.bucket(double(e - 1 - d) / 12.0));
        for (std::size_t i = 1; d > 0 && i < n; ++i) a[i] += rows[i - 1].second * (*rows[i - 1].first)[d];
        for (std::size_t i = 0; i < n; ++i)
            for (std::size_t j = 0; j < n; ++j) var += a[i] * R[i * n + j] * a[j];
    }
    return std::sqrt(var / double(e));
}

// =============================================================================
//  3. Calibração às opções
// =============================================================================
struct QuoteFit {
    bool rate = false;
    std::string factor;
    double expiry = 0.0, tenor = 0.0;
    double market = 0.0, before = 0.0, model = 0.0;  // vol cotada; a do modelo com vol histórica; a do modelo calibrado
};
struct CurveLevel {
    std::string curve;
    std::vector<double> knot, g;  // tenor (anos) e multiplicador da vol histórica
};
struct ImpliedFit {
    GenericMarket market;
    std::vector<QuoteFit> quotes;      // na ordem: juros, depois ativos, como em ImpliedQuotes
    std::vector<CurveLevel> levels;
    std::vector<std::string> kept;     // fatores que ficaram com a vol histórica, por falta de cotação
    double worst() const {             // maior erro relativo
        double e = 0.0;
        for (const auto& q : quotes) e = std::max(e, std::fabs(q.model / q.market - 1.0));
        return e;
    }
};

// `hist`: mercado com vol e correlação históricas (with_history). Juros primeiro, porque a vol do ativo depende deles.
// Ativo: a vol do motor é constante entre dois vencimentos cotados, e cada cotação determina a da sua faixa
// (bootstrap). Depois do último vencimento vale a última faixa. `spot_expiry` > 0 usa UMA vol só, a que fecha a
// cotação mais próxima desse prazo, e deixa as outras como conferência.
inline ImpliedFit calibrate_implied(const GenericMarket& hist, const ImpliedQuotes& q, double spot_expiry = 0.0) {
    ImpliedFit o;
    o.market = hist;
    auto valid = [](double v, const std::string& f) {
        if (!(v > 0.0 && std::isfinite(v))) throw std::invalid_argument("calibracao: vol cotada de " + f + " deve ser positiva");
    };
    for (const auto& x : q.rates) {
        valid(x.vol, x.factor);
        const std::size_t c = hist.curve(x.factor);
        if (hist.curves[c].derived()) throw std::invalid_argument("calibracao: " + x.factor + " e derivada; cote a curva " + hist.curves[c].base_curve);
        o.quotes.push_back({true, x.factor, x.expiry, x.tenor, x.vol, model_rate_vol(hist, c, x.expiry, x.tenor), 0.0});
    }
    for (const auto& x : q.spots) {
        valid(x.vol, x.factor);
        o.quotes.push_back({false, x.factor, x.expiry, 0.0, x.vol, model_spot_vol(hist, hist.scalar(x.factor), x.expiry), 0.0});
    }
    for (std::size_t c = 0; c < hist.curves.size(); ++c) {
        const auto& base = hist.curves[c];
        if (base.derived()) continue;
        const auto qs = q.rates_of(base.name);
        if (qs.empty()) { o.kept.push_back(base.name); continue; }
        std::vector<std::size_t> end;  // último tenor que cada cotação usa
        for (const auto& x : qs) end.push_back(month_index(x.expiry) + month_index(x.tenor) - 1);
        std::sort(end.begin(), end.end());
        end.erase(std::unique(end.begin(), end.end()), end.end());
        // Nó no MEIO do trecho que cada cotação acrescenta. No fim do trecho, acertar a média de um trecho obriga a
        // ponta a compensar a anterior, e g oscila cada vez mais (sobe, zera, sobe).
        std::vector<double> knot;
        for (std::size_t i = 0; i < end.size(); ++i) knot.push_back(0.5 * (double(i ? end[i - 1] + 1 : 1) + double(end[i])));
        auto apply = [&](const std::vector<double>& lg) {
            auto& v = o.market.curves[c].vol;
            for (std::size_t d = 0; d < v[0].size(); ++d) {
                const auto i = static_cast<std::size_t>(std::lower_bound(knot.begin(), knot.end(), double(d)) - knot.begin());
                double g = 0.0;
                if (i == 0) g = std::exp(lg[0]);
                else if (i == knot.size()) g = std::exp(lg.back());
                else {
                    const double u = (double(d) - knot[i - 1]) / (knot[i] - knot[i - 1]);
                    g = (1.0 - u) * std::exp(lg[i - 1]) + u * std::exp(lg[i]);
                }
                for (std::size_t k = 0; k < v.size(); ++k) v[k][d] = g * base.vol[k][d];
            }
        };
        const auto lg = detail_cal_hjm::least_squares([&](const std::vector<double>& x) {
            apply(x);
            std::vector<double> r;
            for (const auto& y : qs) r.push_back(model_rate_vol(o.market, c, y.expiry, y.tenor) / y.vol - 1.0);
            return r;
        }, std::vector<double>(knot.size(), 0.0));
        apply(lg);
        CurveLevel L{base.name, {}, {}};
        for (std::size_t i = 0; i < knot.size(); ++i) L.knot.push_back((knot[i] + 0.5) / 12.0), L.g.push_back(std::exp(lg[i]));
        o.levels.push_back(std::move(L));
    }
    for (std::size_t s = 0; s < hist.scalars.size(); ++s) {
        auto qs = q.spots_of(hist.scalars[s].name);
        if (qs.empty()) { o.kept.push_back(hist.scalars[s].name); continue; }
        if (spot_expiry > 0.0) {
            const auto it = std::min_element(qs.begin(), qs.end(), [&](const auto& a, const auto& b) { return std::fabs(a.expiry - spot_expiry) < std::fabs(b.expiry - spot_expiry); });
            qs = {*it};
        }
        std::sort(qs.begin(), qs.end(), [](const auto& a, const auto& b) { return a.expiry < b.expiry; });
        auto& sc = o.market.scalars[s];
        std::vector<double> edges, sigma;
        for (const auto& y : qs) {
            const double T = double(month_index(y.expiry)) / 12.0;
            if (!edges.empty() && T <= edges.back()) throw std::invalid_argument("calibracao: duas cotacoes de " + sc.name + " no mesmo mes");
            // Var(v) é uma parábola na vol v da faixa nova: três avaliações dão os coeficientes
            auto var = [&](double v) {
                auto g = sigma;
                g.push_back(v);
                sc.vol = 1.0, sc.vol_shape = {edges, g};
                const double z = model_spot_vol(o.market, s, T);
                return z * z * T;
            };
            const double c0 = var(0.0), p = var(1.0), n = var(-1.0), A = 0.5 * (p + n) - c0, B = 0.5 * (p - n), C = c0 - y.vol * y.vol * T;
            const double disc = B * B - 4.0 * A * C, v = disc >= 0.0 ? (-B + std::sqrt(disc)) / (2.0 * A) : -1.0;
            if (!(v > 1e-3 * y.vol)) {
                char b[96];
                std::snprintf(b, sizeof b, "%.2f%% em %.2f anos", 100 * y.vol, y.expiry);
                throw std::invalid_argument("calibracao: a vol cotada de " + sc.name + ", " + b + ", e menor que a que ja vem dos juros e dos vencimentos anteriores");
            }
            sigma.push_back(v), edges.push_back(T);
        }
        edges.pop_back();
        set_vol_term(sc, edges, sigma);
    }
    for (auto& f : o.quotes)
        f.model = f.rate ? model_rate_vol(o.market, o.market.curve(f.factor), f.expiry, f.tenor) : model_spot_vol(o.market, o.market.scalar(f.factor), f.expiry);
    // calibrar em partes (juros, depois um par): o que já tinha vindo de opção continua valendo
    std::string& kept = o.market.vol_kept;
    if (hist.vol_source != "implicita") {
        kept.clear();
        for (const auto& k : o.kept) kept += (kept.empty() ? "" : " ") + k;
    }
    o.market.vol_source = "implicita";
    return o;
}

// Vega por COTAÇÃO: quanto o VA muda quando cada vol cotada sobe 1 (por unidade de vol: multiplique por 1e-4 ou 0.01).
// `vega` é a do motor (GenericResult::vcva, vfva, ...), rodada no mercado CALIBRADO. Recalibra com cada cotação um
// pouco acima e abaixo e multiplica pela vega: nenhuma simulação a mais. Ordem de ImpliedFit::quotes.
inline std::vector<double> quote_vegas(const GenericMarket& hist, const ImpliedQuotes& q, const VolState& vega, double spot_expiry = 0.0) {
    std::vector<double> out;
    auto value = [&](const ImpliedQuotes& b) {
        const GenericMarket m = calibrate_implied(hist, b, spot_expiry).market;
        double v = 0.0;
        for (std::size_t c = 0; c < m.curves.size(); ++c)
            for (std::size_t k = 0; k < m.curves[c].vol.size(); ++k)
                for (std::size_t d = 0; d < m.curves[c].vol[k].size(); ++d) v += vega.curve[c][k][d] * m.curves[c].vol[k][d];
        for (std::size_t x = 0; x < m.scalars.size(); ++x) {
            if (vega.sigma.at(x).size() != m.scalars[x].vol_steps()) throw std::invalid_argument("quote_vegas: a vega nao e do mercado calibrado com estas cotacoes");
            for (std::size_t g = 0; g < m.scalars[x].vol_steps(); ++g) v += vega.sigma[x][g] * m.scalars[x].sigma(g);
        }
        return v;
    };
    for (std::size_t i = 0; i < q.rates.size() + q.spots.size(); ++i) {
        auto up = q, dn = q;
        auto at = [&](ImpliedQuotes& x) -> double& { return i < q.rates.size() ? x.rates[i].vol : x.spots[i - q.rates.size()].vol; };
        const double eps = 1e-3 * at(up);
        at(up) += eps, at(dn) -= eps;
        out.push_back((value(up) - value(dn)) / (2.0 * eps));
    }
    return out;
}

// =============================================================================
//  4. Crédito estocástico (wwr.hpp)
// =============================================================================
struct CirFit {
    double kappa = 0.0, theta = 0.0, sigma = 0.0;
    double kappa_se = 0.0;
    double rho = 0.0;               // com a série de choques passada (0 sem ela)
    double feller = 0.0;            // 2 kappa theta / sigma^2: abaixo de 1 o processo encosta no zero
    std::vector<double> shocks;
};
// Regressão de Euler:  dy/raiz(y) = kappa theta dt / raiz(y) - kappa dt raiz(y) + sigma raiz(dt) eps
// `y`: série de hazard da contraparte, um valor por data; `dt` em anos. `factor`: choques de um fator de juros nas
// mesmas datas (HistoryFit::shocks), para a correlação. kappa sai VIESADO para cima em amostra curta: olhe kappa_se.
inline CirFit estimate_cir(const std::vector<double>& y, double dt, const std::vector<double>& factor = {}) {
    if (y.size() < 13 || !(dt > 0.0)) throw std::invalid_argument("CIR: pede dt > 0 e pelo menos 12 variacoes");
    for (double v : y)
        if (!(v > 0.0)) throw std::invalid_argument("CIR: a hazard precisa ser positiva em todas as datas");
    const std::size_t N = y.size() - 1;
    double s11 = 0, s12 = 0, s22 = 0, b1 = 0, b2 = 0;
    for (std::size_t i = 0; i < N; ++i) {
        const double r = std::sqrt(y[i]), u = dt / r, v = -dt * r, z = (y[i + 1] - y[i]) / r;
        s11 += u * u, s12 += u * v, s22 += v * v, b1 += u * z, b2 += v * z;
    }
    const double det = s11 * s22 - s12 * s12;
    if (!(det > 1e-14 * s11 * s22)) throw std::invalid_argument("CIR: a serie quase nao varia");
    const double kt = (b1 * s22 - b2 * s12) / det;
    CirFit o;
    o.kappa = (b2 * s11 - b1 * s12) / det;
    if (!(o.kappa > 0.0 && kt > 0.0)) throw std::invalid_argument("CIR: a serie nao mostra reversao a media; fixe kappa e estime so sigma");
    o.theta = kt / o.kappa;
    double e2 = 0.0;
    for (std::size_t i = 0; i < N; ++i) {
        const double r = std::sqrt(y[i]);
        o.shocks.push_back((y[i + 1] - y[i]) / r - kt * dt / r + o.kappa * dt * r);
        e2 += o.shocks.back() * o.shocks.back();
    }
    const double var = e2 / double(N - 2);
    o.sigma = std::sqrt(var / dt), o.kappa_se = std::sqrt(var * s11 / det), o.feller = 2.0 * kt / (o.sigma * o.sigma);
    if (!factor.empty()) {
        if (factor.size() != N) throw std::invalid_argument("CIR: o fator de juros precisa de um choque por variacao");
        double fm = 0, sm = 0, ab = 0, aa = 0, bb = 0;
        for (std::size_t i = 0; i < N; ++i) fm += factor[i] / double(N), sm += o.shocks[i] / double(N);
        for (std::size_t i = 0; i < N; ++i) {
            const double a = o.shocks[i] - sm, b = factor[i] - fm;
            ab += a * b, aa += a * a, bb += b * b;
        }
        o.rho = ab / std::sqrt(aa * bb);
    }
    return o;
}

// =============================================================================
//  5. Arquivo de mercado (o que read_market lê)
// =============================================================================
inline void write_market(const std::string& path, const std::string& date, const GenericMarket& m, const std::vector<std::string>& comments = {}) {
    std::ofstream f(path, std::ios::binary);
    f.precision(12);
    auto line = [&](const std::vector<double>& v) {
        for (double x : v) f << ' ' << x + 0.0;
        f << '\n';
    };
    for (const auto& c : comments) f << "# " << c << '\n';
    f << "date " << date << '\n';
    if (m.vol_source == "historica" || m.vol_source == "implicita") f << "vols " << m.vol_source << (m.vol_kept.empty() ? "" : " ") << m.vol_kept << '\n';
    for (const auto& x : m.scalars) {
        if (!x.drift.rate_differential || x.drift.dom != "DI") throw std::invalid_argument("write_market: " + x.name + " nao cabe no arquivo (drift contra o DI)");
        f << "scalar " << x.name << ' ' << x.S0 << ' ' << x.vol << ' ' << x.drift.foreign << '\n';
        if (x.vol_steps() == 1) continue;
        f << "volterm " << x.name;
        for (std::size_t b = 0; b < x.vol_steps(); ++b) {
            f << ' ' << x.sigma(b);
            if (b + 1 < x.vol_steps()) f << ' ' << x.vol_shape.edges[b];
        }
        f << '\n';
    }
    for (const auto& [pair, s] : m.currency_source) f << "source " << pair << ' ' << s.kind << ' ' << s.last_quote << '\n';
    for (const auto& c : m.curves) {
        if (c.derived()) continue;
        f << "curve " << c.name, line(c.f0);
        for (const auto& v : c.vol) f << "vol " << c.name, line(v);
    }
    for (const auto& c : m.curves)
        if (c.derived()) f << "spread " << c.name << ' ' << c.base_curve, line(c.spread);
    for (const auto& c : m.curves)
        if (!c.discounted_by.empty()) f << "projection " << c.name << ' ' << c.discounted_by << '\n';
    std::vector<std::string> names(m.corr.size());
    for (const auto& [n, i] : m.corr.index()) names[i] = n;
    f << "names";
    for (const auto& n : names) f << ' ' << n;
    f << '\n';
    for (const auto& a : names) {
        std::vector<double> r;
        for (const auto& b : names) r.push_back(m.corr.rho(a, b));
        f << "corr", line(r);
    }
    f.close();
    if (!f) throw std::runtime_error("write_market: nao gravei " + path);
}

}  // namespace qf::xa::gmc
