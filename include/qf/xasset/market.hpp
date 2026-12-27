#pragma once
// =============================================================================
//  Fatores de risco do gerador multifator (BRL)
// =============================================================================
//
// O gerador recebe:
//
//   1. Curvas (RateFactor): taxas dos vértices + Hull-White 1F (a, sigma).
//      rates[0] é a curva DOMÉSTICA (DI): o numerário é a conta corrente dela.
//
//   2. Ativos escalares (SpotFactor): spot, vol (constante ou por prazo) e um
//      MODO DE DRIFT:
//        RateDifferential  d ln S = (r_dom - r_for [+ mu] - vol^2/2) dt + vol dW
//                          câmbio (r_for = cupom cambial), IPCA (r_for = juro real)
//        Carry             d ln S = (r_dom - carry [+ mu] - vol^2/2) dt + vol dW
//                          ação com dividend yield
//        Constant          d ln S = (mu - vol^2/2) dt + vol dW
//                          commodity (futuro): mu = 0, vol dada. Também é o
//                          modo de um fator "puramente estatístico" no PFE.
//      ([+ mu] só entra na medida REAL; na neutra ao risco, o drift de um ativo
//       negociado é fixado pela não-arbitragem e mu precisa ser 0.)
//
//   3. Correlações entre os brownianos, na ordem [curvas..., spots...].
//
//   4. A MEDIDA (Measure):
//        RiskNeutral   XVA/preço. Numerário = conta DI, ajustes quanto ligados,
//                      vols tipicamente IMPLÍCITAS.
//        RealWorld     PFE/limites. Sem troca de medida (sem quanto), drifts
//                      estatísticos (mu, theta), vols tipicamente HISTÓRICAS.
//
// Tudo isso é "achatado" num vetor (flatten), que é o vetor de entradas do AAD.

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#include "aad/number.hpp"
#include "qf/curve.hpp"

namespace qf::xa {

enum class Compounding {
    Continuous,  // P = exp(-r t)
    Exp252,      // P = (1 + r)^(-t)            DI, cupom de IPCA (t = du/252)
    Linear360,   // P = 1 / (1 + r * dc/360)    cupom cambial (dc = 365 t)
};

enum class Measure { RiskNeutral, RealWorld };

enum class DriftMode {
    Auto,              // RateDifferential se foreign >= 0, senão Carry
    RateDifferential,  // r_dom - r_for
    Carry,             // r_dom - carry
    Constant,          // mu
};

// Taxa de mercado de um vértice -> taxa zero contínua (o que a curva usa).
// Com T = Number a conversão entra na fita, e a sensibilidade sai na taxa de
// mercado (ex.: por bp de taxa DI 252), não na contínua.
template <class T>
T to_continuous(const T& r, double t, Compounding c) {
    switch (c) {
        case Compounding::Exp252:
            return aad::log(1.0 + r);
        case Compounding::Linear360:
            return aad::log(1.0 + r * (t * 365.0 / 360.0)) / t;
        default:
            return r;
    }
}

struct RateFactor {
    std::string name;
    std::vector<double> pillars;  // anos
    std::vector<double> rates;    // taxa de mercado de cada vértice
    Compounding comp = Compounding::Exp252;
    double a = 0.05;      // reversão à média do HW
    double sigma = 0.01;  // vol normal do HW (por ano, em unidade de taxa)
    double theta = 0.0;   // drift extra do x, só na medida real: dx = (-a x + theta) dt + ...
};

struct SpotFactor {
    std::string name;
    double spot = 1.0;
    double vol = 0.10;   // vol lognormal constante (ignorada se houver vol_term)
    int foreign = -1;    // curva estrangeira (modo RateDifferential)
    double carry = 0.0;  // modo Carry
    DriftMode drift = DriftMode::Auto;
    double mu = 0.0;     // modo Constant; prêmio de risco na medida real
    int quanto_fx = -1;  // ativo cotado em moeda estrangeira: spot do câmbio (BRL por unidade)
                         // cujo quanto entra no drift na medida neutra ao risco
    // Vol por prazo (instantânea, constante por faixa): vol_term[i] vale em
    // [vol_times[i-1], vol_times[i]); a última faixa se estende para sempre.
    std::vector<double> vol_times;
    std::vector<double> vol_term;

    DriftMode mode() const {
        if (drift != DriftMode::Auto) return drift;
        return foreign >= 0 ? DriftMode::RateDifferential : DriftMode::Carry;
    }
    bool has_term_vol() const { return !vol_term.empty(); }
    std::size_t n_vols() const { return has_term_vol() ? vol_term.size() : 1; }
    // Índice da faixa de vol que contém t.
    std::size_t vol_bucket(double t) const {
        std::size_t i = 0;
        while (i + 1 < vol_term.size() && t >= vol_times[i] - 1e-12) ++i;
        return i;
    }
};

inline std::string tenor_label(double t) {
    char buf[32];
    if (t < 1.0)
        std::snprintf(buf, sizeof(buf), "%gm", t * 12.0);
    else
        std::snprintf(buf, sizeof(buf), "%gy", t);
    return buf;
}

struct Market {
    std::vector<RateFactor> rates;  // rates[0] = doméstica
    std::vector<SpotFactor> spots;
    std::vector<std::vector<double>> corr;  // (R+M) x (R+M)
    Measure measure = Measure::RiskNeutral;

    // Ajuste de drift das taxas estrangeiras na medida doméstica (quanto).
    // Existe só para o teste provar que, sem ele, o forward de câmbio sai errado.
    bool quanto_drift = true;

    std::size_t n_rates() const { return rates.size(); }
    std::size_t n_spots() const { return spots.size(); }
    std::size_t n_drivers() const { return rates.size() + spots.size(); }
    bool real_world() const { return measure == Measure::RealWorld; }

    std::string driver_name(std::size_t i) const {
        return i < rates.size() ? rates[i].name : spots[i - rates.size()].name;
    }

    // Spot que tem a curva k como estrangeira (-1 se nenhum).
    int spot_of_foreign(std::size_t k) const {
        for (std::size_t m = 0; m < spots.size(); ++m)
            if (spots[m].mode() == DriftMode::RateDifferential && spots[m].foreign == static_cast<int>(k))
                return static_cast<int>(m);
        return -1;
    }

    // mu é entrada do AAD? (modo Constant, ou qualquer modo na medida real)
    bool has_mu(const SpotFactor& s) const { return s.mode() == DriftMode::Constant || real_world(); }

    // Pontos que precisam estar na grade de simulação (troca de faixa de vol).
    std::vector<double> vol_knots() const {
        std::vector<double> k;
        for (const auto& s : spots)
            for (std::size_t i = 0; i + 1 < s.vol_term.size(); ++i) k.push_back(s.vol_times[i]);
        return k;
    }

    void validate() const {
        if (rates.empty()) throw std::invalid_argument("Market: precisa de pelo menos a curva domestica");
        for (const auto& r : rates) {
            if (r.pillars.empty() || r.pillars.size() != r.rates.size())
                throw std::invalid_argument("Market: curva " + r.name + " com vertices/taxas inconsistentes");
            if (r.a <= 0.0 || r.sigma <= 0.0)
                throw std::invalid_argument("Market: a e sigma do HW precisam ser > 0 (" + r.name + ")");
            if (!real_world() && r.theta != 0.0)
                throw std::invalid_argument("Market: theta (drift real) de " + r.name +
                                            " so faz sentido na medida real");
        }
        std::vector<int> used(rates.size(), 0);
        for (std::size_t m = 0; m < spots.size(); ++m) {
            const auto& s = spots[m];
            const DriftMode md = s.mode();
            if (md == DriftMode::RateDifferential) {
                if (s.foreign <= 0 || s.foreign >= static_cast<int>(rates.size()))
                    throw std::invalid_argument("Market: " + s.name +
                                                " precisa de uma curva estrangeira valida (nao a domestica)");
                if (used[s.foreign]++) throw std::invalid_argument("Market: cada curva estrangeira serve a um spot so");
            } else if (s.foreign >= 0) {
                throw std::invalid_argument("Market: " + s.name + " tem curva estrangeira mas o drift nao a usa");
            }
            if (!real_world() && md != DriftMode::Constant && s.mu != 0.0)
                throw std::invalid_argument(
                    "Market: na medida neutra ao risco o drift de " + s.name +
                    " e fixado pela nao-arbitragem (mu precisa ser 0); use RealWorld ou DriftMode::Constant");
            if (s.quanto_fx >= 0 && (s.quanto_fx >= static_cast<int>(spots.size()) || s.quanto_fx == static_cast<int>(m)))
                throw std::invalid_argument("Market: quanto_fx invalido em " + s.name);
            if (s.quanto_fx >= 0 && md != DriftMode::Constant)
                throw std::invalid_argument("Market: quanto_fx so e suportado no modo Constant (" + s.name + ")");
            if (s.has_term_vol()) {
                if (s.vol_times.size() != s.vol_term.size())
                    throw std::invalid_argument("Market: vol_times e vol_term com tamanhos diferentes em " + s.name);
                for (std::size_t i = 0; i < s.vol_term.size(); ++i) {
                    if (s.vol_term[i] <= 0.0) throw std::invalid_argument("Market: vol <= 0 em " + s.name);
                    if (i && !(s.vol_times[i] > s.vol_times[i - 1]))
                        throw std::invalid_argument("Market: vol_times nao crescente em " + s.name);
                }
            } else if (s.vol <= 0.0) {
                throw std::invalid_argument("Market: vol <= 0 em " + s.name);
            }
        }
        const std::size_t d = n_drivers();
        if (corr.size() != d) throw std::invalid_argument("Market: matriz de correlacao com tamanho errado");
        for (std::size_t i = 0; i < d; ++i) {
            if (corr[i].size() != d) throw std::invalid_argument("Market: matriz de correlacao nao quadrada");
            if (corr[i][i] != 1.0) throw std::invalid_argument("Market: diagonal da correlacao deve ser 1");
            for (std::size_t j = 0; j < i; ++j)
                if (corr[i][j] != corr[j][i]) throw std::invalid_argument("Market: correlacao nao simetrica");
        }
    }

    // ---- vetor de entradas do AAD -------------------------------------------
    // Ordem: por curva [vértices..., a, sigma, (theta)];
    //        por spot [spot, vol(s)..., (carry), (mu)];
    //        correlações do triângulo superior, linha a linha.
    std::vector<std::string> names() const {
        std::vector<std::string> n;
        for (const auto& r : rates) {
            for (double p : r.pillars) n.push_back(r.name + " " + tenor_label(p));
            n.push_back(r.name + " a");
            n.push_back(r.name + " sigma");
            if (real_world()) n.push_back(r.name + " theta");
        }
        for (const auto& s : spots) {
            n.push_back(s.name + " spot");
            if (s.has_term_vol()) {
                double prev = 0.0;
                for (std::size_t i = 0; i < s.vol_term.size(); ++i) {
                    const bool last = i + 1 == s.vol_term.size();
                    n.push_back(s.name + " vol " + tenor_label(prev) + (last ? "+" : "-" + tenor_label(s.vol_times[i])));
                    prev = s.vol_times[i];
                }
            } else {
                n.push_back(s.name + " vol");
            }
            if (s.mode() == DriftMode::Carry) n.push_back(s.name + " carry");
            if (has_mu(s)) n.push_back(s.name + " mu");
        }
        for (std::size_t i = 0; i < n_drivers(); ++i)
            for (std::size_t j = i + 1; j < n_drivers(); ++j)
                n.push_back("rho(" + driver_name(i) + "," + driver_name(j) + ")");
        return n;
    }

    std::vector<double> flatten() const {
        std::vector<double> x;
        for (const auto& r : rates) {
            x.insert(x.end(), r.rates.begin(), r.rates.end());
            x.push_back(r.a);
            x.push_back(r.sigma);
            if (real_world()) x.push_back(r.theta);
        }
        for (const auto& s : spots) {
            x.push_back(s.spot);
            if (s.has_term_vol())
                x.insert(x.end(), s.vol_term.begin(), s.vol_term.end());
            else
                x.push_back(s.vol);
            if (s.mode() == DriftMode::Carry) x.push_back(s.carry);
            if (has_mu(s)) x.push_back(s.mu);
        }
        for (std::size_t i = 0; i < n_drivers(); ++i)
            for (std::size_t j = i + 1; j < n_drivers(); ++j) x.push_back(corr[i][j]);
        return x;
    }

    void unflatten(const std::vector<double>& x) {
        std::size_t p = 0;
        for (auto& r : rates) {
            for (double& v : r.rates) v = x.at(p++);
            r.a = x.at(p++);
            r.sigma = x.at(p++);
            if (real_world()) r.theta = x.at(p++);
        }
        for (auto& s : spots) {
            s.spot = x.at(p++);
            if (s.has_term_vol())
                for (double& v : s.vol_term) v = x.at(p++);
            else
                s.vol = x.at(p++);
            if (s.mode() == DriftMode::Carry) s.carry = x.at(p++);
            if (has_mu(s)) s.mu = x.at(p++);
        }
        for (std::size_t i = 0; i < n_drivers(); ++i)
            for (std::size_t j = i + 1; j < n_drivers(); ++j) corr[i][j] = corr[j][i] = x.at(p++);
    }
};

// Curva zero (contínua) a partir das taxas de mercado de um fator.
template <class T>
ZeroCurve<T> make_curve(const RateFactor& f, const std::vector<T>& rates) {
    std::vector<T> z;
    z.reserve(rates.size());
    for (std::size_t i = 0; i < rates.size(); ++i) z.push_back(to_continuous(rates[i], f.pillars[i], f.comp));
    return ZeroCurve<T>(f.pillars, std::move(z));
}

inline ZeroCurve<double> make_curve(const RateFactor& f) { return make_curve<double>(f, f.rates); }

}  // namespace qf::xa
