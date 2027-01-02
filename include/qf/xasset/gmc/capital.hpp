#pragma once
// KVA: o custo de manter capital regulatório até o vencimento. Só usa os perfis de exposição: não simula de novo.
//
//    KVA = gamma x soma E[D(t) K(t)] Q_C(t) Q_B(t) dt          (ponto da esquerda; sem survival_weighting, Q = 1)
//    K = K_ccr + K_cva,  K_ccr = ratio x peso x EAD
//    EAD   Epe    alfa x max(V - C, 0)                         proxy, para qualquer produto
//          AddOn  alfa x (max(V - C, 0) + AddOn(t))            SA-CCR simplificado
//    K_cva (BA-CVA reduzido)  12,5 ratio x 0,65 x raiz((rho soma S)^2 + (1 - rho^2) soma S^2),
//          S = peso_cva / alfa x EAD x (1 - e^{-0,05 M}) / 0,05,  M = prazo que falta ao trade mais longo
//
// Cada netting set é uma contraparte. K_cva não é aditivo: cada um recebe a parte de Euler, que soma o total exato.
// Simplificações e conta à mão: docs/conceitos/kva.md

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "qf/xasset/gmc/results.hpp"

namespace qf::xa::gmc {

// Pesos do padrão de Basileia para EMPRESAS: crédito (CRE20) e CVA, setor "outros" (MAR50). Banco, soberano e a regra
// local têm outros números: confira com a área de capital. Rating sem mapa é erro.
inline CapitalWeights corporate_weights(const std::string& rating) {
    static const std::map<std::string, CapitalWeights> w{{"AAA", {0.20, 0.05}}, {"AA", {0.20, 0.05}}, {"A", {0.50, 0.05}}, {"BBB", {0.75, 0.05}},
                                                         {"BB", {1.00, 0.12}},  {"B", {1.50, 0.12}},  {"CCC", {1.50, 0.12}}, {"NR", {1.00, 0.12}}};
    const auto it = w.find(rating);
    if (it == w.end()) throw std::invalid_argument("KVA: rating sem peso de risco: '" + rating + "'");
    return it->second;
}

struct Supervisory {
    double factor, vol;  // fator do AddOn e vol do delta das opções (CRE52)
};
inline Supervisory supervisory(SupervisoryClass c) {
    return c == SupervisoryClass::Fx ? Supervisory{0.04, 0.15} : c == SupervisoryClass::Equity ? Supervisory{0.32, 1.20} : Supervisory{0.18, 0.70};
}
inline double supervisory_duration(double years) { return (1.0 - std::exp(-0.05 * years)) / 0.05; }

inline double last_payment(const GenericTrade& t) {
    double T = 0.0;
    for (const auto& f : t.flows) T = std::max(T, f.t_pay);
    for (const auto& l : t.cdi)
        for (double p : l.pay_dates) T = std::max(T, p);
    for (const auto& l : t.floats)
        for (double p : l.pay_dates) T = std::max(T, p);
    return T;
}

// Produto ou ativo para o qual o AddOn não tem regra
struct NoAddOn : std::invalid_argument {
    using std::invalid_argument::invalid_argument;
};

// AddOn do netting set em t, com os notionais que ainda restam, o câmbio de hoje e o multiplicador em 1 (o maior possível).
//   trade com ativo   notional do maior fluxo em aberto x preço de hoje; opção: x delta regulatório. Compensa por ativo
//   sem ativo         saldo da perna flutuante x duração regulatória. Compensa na moeda inteira, sem separar por prazo
inline double add_on(const GenericNettingSet& s, const GenericMarket& m, const std::vector<double>& spot, const CapitalTerms& c, double t) {
    constexpr double eps = 1e-9;
    double rates = 0.0;
    std::map<std::string, double> assets;
    for (const auto& x : s.trades) {
        const double left = last_payment(x) - t;
        if (left <= eps) continue;
        auto refuse = [&](const char* what) { throw NoAddOn("sem regra para " + std::string(what) + " (trade " + x.id + ")"); };
        if (x.reference) refuse("CDS");
        const Csa* csa = x.csa ? &*x.csa : s.csa ? &*s.csa : nullptr;
        const double mf = csa ? 1.5 * std::sqrt(std::max(csa->mpor_days, 10) / 252.0) : std::sqrt(std::min(std::max(left, 10.0 / 252.0), 1.0));
        auto outstanding = [&](const auto& l) {
            double N = l.notional;
            for (std::size_t j = 0; j < l.pay_dates.size(); ++j)
                if (l.pay_dates[j] <= t + eps) N -= !l.amort.empty() ? std::copysign(l.amort[j], l.notional) : j + 1 == l.pay_dates.size() ? N : 0.0;
            return N;
        };
        std::map<std::string, std::pair<double, double>> by;  // ativo -> {maior fluxo linear, soma dos deltas das opções}
        double fixed = 0.0, floating = 0.0;
        for (const auto& f : x.flows) {
            if (f.barrier) refuse("barreira");
            if (f.lookback) refuse("lookback");
            if (!f.average.empty() || f.floating_strike) refuse("media");
            if (!f.per.empty() || f.t_reset) refuse("razao entre ativos ou reset");
            if (!f.credit.empty()) refuse("credito");
            if (f.scalar.empty()) {
                if (f.t_pay > t + eps && std::fabs(f.amount) > std::fabs(fixed)) fixed = f.amount;
                continue;
            }
            auto& q = by[f.scalar];
            const double T = f.t_fix.value_or(f.t_pay) - t;
            if (T <= eps || f.fixing) continue;
            if (!f.option) {
                if (std::fabs(f.amount) > std::fabs(q.first)) q.first = f.amount;
                continue;
            }
            const auto cls = c.classes.find(f.scalar);
            const double v = cls == c.classes.end() ? 1.0 : supervisory(cls->second).vol * std::sqrt(T);
            const double d1 = std::log(spot[m.scalar(f.scalar)] / f.strike) / v + 0.5 * v;
            q.second += f.amount * 0.5 * (f.call ? std::erfc(-d1 / std::sqrt(2.0)) : -std::erfc(d1 / std::sqrt(2.0)));
        }
        for (const auto& l : x.cdi) floating += outstanding(l);
        for (const auto& l : x.floats) {
            if (l.option != RateOption::None) refuse("cap ou floor");
            if (l.scalar.empty()) floating += outstanding(l);
            else if (const double N = outstanding(l); std::fabs(N) > std::fabs(by[l.scalar].first)) by[l.scalar].first = N;
        }
        if (by.empty()) rates += (floating != 0.0 ? floating : -fixed) * supervisory_duration(left) * mf;
        for (const auto& [name, q] : by) assets[name] += (q.first + q.second) * spot[m.scalar(name)] * mf;
    }
    double out = 0.005 * std::fabs(rates);
    for (const auto& [name, d] : assets) {
        const auto it = c.classes.find(name);
        if (it == c.classes.end()) throw NoAddOn("ativo " + name + " sem classe regulatoria");
        out += supervisory(it->second).factor * std::fabs(d);
    }
    return out;
}

// `s0`: curvas e preços de hoje. Mudar gamma, ratio, pesos ou as curvas de crédito não pede outra simulação: chame de novo.
inline KvaResult kva(const GenericResult& r, const std::vector<GenericNettingSet>& sets, const GenericMarket& m, const State& s0, const XvaCurves& c,
                     const CapitalTerms& k) {
    KvaResult o;
    if (k.cost == 0.0) return o;
    const std::size_t N = r.sets.size(), E = r.t.size() - 1;
    if (!(k.cost > 0.0) || !(k.ratio > 0.0) || !(k.alpha > 0.0) || k.cva_rho < 0.0 || k.cva_rho > 1.0) throw std::invalid_argument("KVA: parametros invalidos");
    if (sets.size() != N || c.hazard.size() != N || k.weights.size() != N) throw std::invalid_argument("KVA: e preciso um peso de risco por netting set, na ordem da carteira");
    for (const auto& w : k.weights)
        if (!(w.ccr >= 0.0) || !(w.cva >= 0.0)) throw std::invalid_argument("KVA: peso de risco negativo");
    const auto& f = s0.curve[m.curve(m.numeraire)];
    auto discount = [&](double t) {  // E[D(t)]
        double a = 0.0, days = t * kDaysPerYear;
        for (std::size_t j = 0; days > 0.0; ++j, days -= kDaysPerBucket) a += f[std::min(j, f.size() - 1)] * std::min<double>(days, kDaysPerBucket) / kDaysPerYear;
        return std::exp(-a);
    };
    std::vector<double> end(N, 0.0), S(N);
    for (std::size_t n = 0; n < N; ++n) {
        for (const auto& t : sets[n].trades) end[n] = std::max(end[n], last_payment(t));
        o.sets.push_back({sets[n].id, {}, {}, {}, 0.0, 0.0, 0.0});
    }
    for (std::size_t e = 0; e < E; ++e) {
        const double t = r.t[e], w0 = k.cost * (r.t[e + 1] - t) * (c.survival_weighting ? std::exp(-c.own.hazard.integral(t)) : 1.0);
        const double P = discount(t);
        double sum = 0.0, squares = 0.0;
        for (std::size_t n = 0; n < N; ++n) {
            auto& q = o.sets[n];
            const double qc = c.survival_weighting ? std::exp(-c.hazard[n].integral(t)) : 1.0;
            const double ead = k.alpha * (r.sets[n].epe[e] + (k.weights[n].method.value_or(k.method) == CapitalMethod::AddOn ? P * add_on(sets[n], m, s0.scalar, k, t) : 0.0));
            const double scva = k.weights[n].cva / k.alpha * ead * supervisory_duration(std::max(end[n] - t, 0.0));
            q.ead.push_back(ead);
            q.k_ccr.push_back(k.ratio * k.weights[n].ccr * ead);
            q.ccr += w0 * qc * q.k_ccr.back();
            q.cva_alone += w0 * qc * 12.5 * k.ratio * k.cva_scale * scva;
            S[n] = scva * qc, sum += S[n], squares += S[n] * S[n];
            q.k_cva.push_back(0.0);
        }
        const double rho2 = k.cva_rho * k.cva_rho, root = std::sqrt(rho2 * sum * sum + (1.0 - rho2) * squares);
        for (std::size_t n = 0; n < N && root > 0.0; ++n) {
            const double part = 12.5 * k.ratio * k.cva_scale * S[n] * (rho2 * sum + (1.0 - rho2) * S[n]) / root;
            o.sets[n].cva += w0 * part;
            o.sets[n].k_cva[e] = part;
        }
    }
    for (const auto& q : o.sets) o.ccr += q.ccr, o.cva += q.cva;
    return o;
}

}  // namespace qf::xa::gmc
