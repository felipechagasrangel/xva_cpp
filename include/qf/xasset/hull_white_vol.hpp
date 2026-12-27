#pragma once
// =============================================================================
//  VOL HULL-WHITE dentro do HJM de generic_mc.hpp (docs/conceitos/vol_hull_white.md)
// =============================================================================
//
// Hull-White é o HJM em que cada fator de vol é UMA exponencial no tenor:
//
//   sigma_k(tau) = sigma_k e^{-a_k tau}      a_k: reversão à média, por ano
//
// O motor recebe a vol como matriz [fator][tenor], então nada nele muda: drift, quanto, convexidade,
// adjunto e vega são os mesmos. Este arquivo só escreve a matriz e as correlações.
//
//   HullWhiteVol p{{0.05}, {0.015}};                       // 1 fator, parâmetros dados
//   GenericMarket m1 = with_hull_white(m, "DI", p);
//   HullWhiteVol q = fit_hull_white(m, "DI", 3);           // 3 fatores, a partir da PCA que está em m
//   GenericMarket m2 = hull_white_market(m, 3);            // todas as curvas
//   HullWhiteVega v = hull_white_vega(r.vcva.curve[c], q, h);  // vega em a_k e sigma_k
//
// Os fatores da PCA são independentes; os do Hull-White são CORRELACIONADOS (dW_a dW_b = corr).

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "qf/xasset/generic_mc.hpp"
#include "qf/xasset/hjm_mf.hpp"

namespace qf::xa::gmc {

struct HullWhiteVol {
    std::vector<double> a, sigma;                      // por fator
    std::vector<double> corr;                          // [J x J] entre os fatores; vazio = independentes
    std::map<std::string, std::vector<double>> cross;  // com os outros fatores do mercado, por nome; quem falta: 0
    double rel_err = 0.0;                              // erro do ajuste: ||vol - ajuste|| / ||vol||
    double var_ratio = 1.0;                            // variância do ajuste / da original, somada nos tenors

    std::size_t factors() const { return a.size(); }
    double rho(std::size_t i, std::size_t j) const { return corr.empty() ? double(i == j) : corr[i * a.size() + j]; }
};

namespace detail {
// média de e^{-a tau} numa célula de largura h, dividida pelo valor no começo dela: (1 - e^{-x}) / x, x = a h
inline double cell_mean(double x) { return std::fabs(x) < 1e-8 ? 1.0 - 0.5 * x : -std::expm1(-x) / x; }
inline double cell_mean_slope(double x) { return std::fabs(x) < 1e-3 ? -0.5 + x / 3.0 - x * x / 8.0 : (std::exp(-x) * (1.0 + x) - 1.0) / (x * x); }
}  // namespace detail

// A matriz [fator][tenor]: média da vol na célula de cada tenor
inline std::vector<std::vector<double>> hull_white_rows(const HullWhiteVol& p, std::size_t M, double h) {
    std::vector<std::vector<double>> v(p.factors(), std::vector<double>(M));
    for (std::size_t k = 0; k < p.factors(); ++k)
        for (std::size_t d = 0; d < M; ++d) v[k][d] = p.sigma[k] * detail::cell_mean(p.a[k] * h) * std::exp(-p.a[k] * h * d);
    return v;
}

// O mercado com a vol da curva trocada. As correlações entre os outros fatores não mudam.
inline GenericMarket with_hull_white(GenericMarket m, const std::string& curve, const HullWhiteVol& p) {
    CurveRiskFactors& c = m.curves[m.curve(curve)];
    const std::size_t J = p.factors();
    if (c.derived()) throw std::invalid_argument("Hull-White: a curva " + curve + " e derivada, sem vol propria");
    if (J == 0 || p.sigma.size() != J || (!p.corr.empty() && p.corr.size() != J * J)) throw std::invalid_argument("Hull-White: a, sigma e corr com tamanhos diferentes");
    for (std::size_t k = 0; k < J; ++k)
        if (!(p.a[k] >= 0.0 && p.sigma[k] > 0.0)) throw std::invalid_argument("Hull-White: pede a >= 0 e sigma > 0");
    std::vector<std::string> names;
    for (const auto& [n, i] : m.corr.index()) {
        bool own = false;
        for (std::size_t k = 0; k < c.vol.size(); ++k) own = own || n == c.factor_name(k);
        if (!own) names.push_back(n);
    }
    const std::size_t n0 = names.size(), n = n0 + J;
    for (const auto& [who, r] : p.cross)
        if (r.size() != J || std::find(names.begin(), names.end(), who) == names.end()) throw std::invalid_argument("Hull-White: correlacao com fator desconhecido " + who);
    for (std::size_t k = 0; k < J; ++k) names.push_back(c.factor_name(k));
    std::vector<double> R(n * n);
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = 0; j <= i; ++j) {
            double r = 1.0;
            if (i != j && i < n0) r = m.corr.rho(names[i], names[j]);
            else if (i != j && j >= n0) r = p.rho(i - n0, j - n0);
            else if (i != j) {
                const auto q = p.cross.find(names[j]);
                r = q == p.cross.end() ? 0.0 : q->second[i - n0];
            }
            R[i * n + j] = R[j * n + i] = r;
        }
    c.vol = hull_white_rows(p, c.vol.empty() ? c.f0.size() : c.vol[0].size(), c.h);
    m.corr = CorrelationData(names, std::move(R));
    return m;
}

// Hull-White de J fatores mais perto da vol que está na curva.
//   J >= 2  mínimos quadrados em cada linha da matriz: S[k][d] ~ sum_m c[k][m] e^{-a_m d h}. O fator m do Hull-White é o
//           browniano sum_k c[k][m] W_k / |.|: as correlações dele com os irmãos, o câmbio e as outras curvas saem daí,
//           e a matriz de correlação continua válida.
//   J = 1   ajusta a vol TOTAL de cada tenor. Uma exponencial só na matriz inteira perderia a variância dos outros fatores.
// `a` fixa as reversões (recalibração diária: só sigma e correlação mudam). Vazio: procura.
// `years`: ajusta só os tenors até esse prazo (o da carteira). 0 = todos. O resto da curva segue as exponenciais.
inline HullWhiteVol fit_hull_white(const GenericMarket& m, const std::string& curve, std::size_t J, std::vector<double> a = {}, double years = 0.0) {
    CurveRiskFactors c = m.curves[m.curve(curve)];
    const std::size_t K = c.vol.size(), all = c.vol.empty() ? 0 : c.vol[0].size();
    const std::size_t M = years > 0.0 ? std::min(all, static_cast<std::size_t>(std::lround(years / c.h)) + 1) : all;
    if (c.derived()) throw std::invalid_argument("Hull-White: a curva " + curve + " e derivada, sem vol propria");
    if (J == 0 || J > std::min<std::size_t>(K, 3)) throw std::invalid_argument("Hull-White: de 1 a 3 fatores, e nao mais que os " + std::to_string(K) + " da curva " + curve);
    if (!a.empty() && a.size() != J) throw std::invalid_argument("Hull-White: uma reversao por fator");
    if (M < 3 * J + 1) throw std::invalid_argument("Hull-White: prazo curto demais para o ajuste");
    for (auto& row : c.vol) row.resize(M);
    std::vector<std::string> own;
    for (std::size_t k = 0; k < K; ++k) own.push_back(c.factor_name(k));
    const std::vector<double> R = m.corr.submatrix(own);
    auto cov = [&](const std::vector<double>& x, const std::vector<double>& y) {
        double s = 0.0;
        for (std::size_t i = 0; i < K; ++i)
            for (std::size_t j = 0; j < K; ++j) s += x[i] * R[i * K + j] * y[j];
        return s;
    };
    const ForwardVols full{c.h, c.vol};
    std::vector<double> total(M);
    for (std::size_t d = 0; d < M; ++d) {
        std::vector<double> s(K);
        for (std::size_t k = 0; k < K; ++k) s[k] = c.vol[k][d];
        total[d] = std::sqrt(cov(s, s));
    }
    const ForwardVols target = J == 1 ? ForwardVols{c.h, {total}} : full;

    ExpVolFit fit = a.empty() ? fit_exp_vols_search(target, J) : fit_exp_vols(target, a);
    if (a.empty())  // a busca é numa grade: refina cada reversão, com passo decrescente, sem deixar duas se juntarem
        for (double step = 0.12; step > 1e-5;) {
            bool better = false;
            for (std::size_t q = 0; q < J; ++q)
                for (double s : {step, -step}) {
                    std::vector<double> b = fit.b;
                    b[q] = std::max(b[q] * (1.0 + s) + 0.01 * s, 0.0);
                    bool apart = true;
                    for (std::size_t i = 1; i < J; ++i) apart = apart && b[i] >= 2.0 * b[i - 1] && b[i] > b[i - 1] + 0.02;
                    if (!apart) continue;
                    ExpVolFit f = fit_exp_vols(target, b);
                    if (f.rel_err < fit.rel_err - 1e-13) fit = std::move(f), better = true;
                }
            if (!better) step *= 0.5;
        }
    const ExpVolFit dir = J == 1 ? fit_exp_vols(full, fit.b) : fit;

    HullWhiteVol p;
    p.a = fit.b, p.rel_err = fit.rel_err, p.corr.assign(J * J, 1.0);
    std::vector<std::vector<double>> load(J, std::vector<double>(K));  // brownianos do Hull-White nos da PCA, norma 1
    for (std::size_t j = 0; j < J; ++j) {
        for (std::size_t k = 0; k < K; ++k) load[j][k] = dir.c[k][j];
        const double norm = std::sqrt(cov(load[j], load[j]));
        if (!(norm > 0.0)) throw std::invalid_argument("Hull-White: vol nula na curva " + curve);
        for (double& x : load[j]) x /= norm;
        p.sigma.push_back((J == 1 ? std::fabs(fit.c[0][0]) : norm) / detail::cell_mean(p.a[j] * c.h));
    }
    for (std::size_t i = 0; i < J; ++i)
        for (std::size_t j = 0; j < i; ++j) p.corr[i * J + j] = p.corr[j * J + i] = cov(load[i], load[j]);
    for (const auto& [n, i] : m.corr.index()) {
        if (std::find(own.begin(), own.end(), n) != own.end()) continue;
        std::vector<double> r(J, 0.0);
        for (std::size_t j = 0; j < J; ++j)
            for (std::size_t k = 0; k < K; ++k) r[j] += load[j][k] * m.corr.rho(own[k], n);
        p.cross[n] = std::move(r);
    }
    const auto rows = hull_white_rows(p, M, c.h);
    double v = 0.0, w = 0.0;
    for (std::size_t d = 1; d < M; ++d) {
        w += total[d] * total[d];
        for (std::size_t i = 0; i < J; ++i)
            for (std::size_t j = 0; j < J; ++j) v += rows[i][d] * p.rho(i, j) * rows[j][d];
    }
    p.var_ratio = v / w;
    return p;
}

// Todas as curvas com vol própria, com até J fatores cada (nunca mais que os que a curva tem)
inline GenericMarket hull_white_market(GenericMarket m, std::size_t J, std::map<std::string, HullWhiteVol>* params = nullptr, double years = 0.0) {
    std::vector<std::string> names;
    for (const auto& c : m.curves) {  // curva sem vol (moeda de currency.hpp) fica como está, e a hazard de um CDS já é de 1 fator
        bool any = false;
        for (const auto& row : c.vol) any = any || std::any_of(row.begin(), row.end(), [](double v) { return v != 0.0; });
        if (!c.derived() && c.credit_of.empty() && any) names.push_back(c.name);
    }
    for (const auto& n : names) {
        const HullWhiteVol p = fit_hull_white(m, n, std::min(J, m.curves[m.curve(n)].vol.size()), {}, years);
        m = with_hull_white(std::move(m), n, p);
        if (params) (*params)[n] = p;
    }
    return m;
}

// Regra da cadeia: a vega da matriz (GenericResult::vcva.curve[c], ...) nos parâmetros. Sem nova simulação.
// Com as correlações paradas.
struct HullWhiteVega {
    std::vector<double> a, sigma;  // dXVA/da_k, dXVA/dsigma_k
};
inline HullWhiteVega hull_white_vega(const std::vector<std::vector<double>>& vega, const HullWhiteVol& p, double h) {
    if (vega.size() != p.factors()) throw std::invalid_argument("Hull-White: vega de outra curva");
    HullWhiteVega o{std::vector<double>(p.factors(), 0.0), std::vector<double>(p.factors(), 0.0)};
    for (std::size_t k = 0; k < p.factors(); ++k) {
        const double x = p.a[k] * h, g = detail::cell_mean(x), dg = h * detail::cell_mean_slope(x);
        for (std::size_t d = 0; d < vega[k].size(); ++d) {
            const double e = std::exp(-x * d);
            o.sigma[k] += vega[k][d] * g * e;
            o.a[k] += vega[k][d] * p.sigma[k] * e * (dg - h * d * g);
        }
    }
    return o;
}

}  // namespace qf::xa::gmc
