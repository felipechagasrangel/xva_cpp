#pragma once
// Mercado e carteira SINTÉTICOS para o teste e o demo de generic_mc.hpp.
// Nenhum número aqui é calibrado: são ordens de grandeza plausíveis.

#include <string>
#include <vector>

#include "qf/xasset/generic_mc.hpp"

namespace qf::xa::gmc::sample {

struct Size {
    std::size_t curves = 2;      // curvas HJM (a 1a é o DI, a 2a é USD); há sempre + 1 derivada (NTNB)
    std::size_t spots = 4;       // USDBRL, EQ1, CO2, EQ3, CO4, ...
    std::size_t trades = 20;
    double years = 5.0;          // vencimento mais longo
};

enum class CsaKind { None, Threshold, Mta };

inline GenericMarket market(const Size& z) {
    if (z.curves < 2 || z.spots < 3) throw std::invalid_argument("sample: minimo de 2 curvas e 3 spots");
    GenericMarket m;
    m.numeraire = "DI";
    const std::size_t M = static_cast<std::size_t>(std::lround(z.years * 12.0));
    std::vector<std::string> names;
    std::vector<double> load;  // correlação = produto das cargas num fator comum
    for (std::size_t c = 0; c < z.curves; ++c) {
        CurveRiskFactors v;
        v.name = c == 0 ? "DI" : c == 1 ? "USD" : "CURVE" + std::to_string(c);
        const double level = c == 0 ? 0.13 : 0.03 + 0.005 * static_cast<double>(c % 4);
        const double size = c == 0 ? 1.0 : 0.6;
        const std::size_t K = c == 0 ? 3 : 2;
        v.vol.assign(K, std::vector<double>(M));
        for (std::size_t j = 0; j < M; ++j) {
            const double t = static_cast<double>(j) / 12.0;
            v.f0.push_back(level + 0.01 * (1.0 - std::exp(-t / 2.0)));
            v.vol[0][j] = size * 0.014 * std::exp(-0.05 * t);               // nível
            v.vol[1][j] = size * 0.007 * (1.0 - 2.0 * std::exp(-t / 2.0));  // inclinação
            if (K > 2) v.vol[2][j] = 0.004 * (4.0 * t / 2.0 * std::exp(1.0 - t / 2.0) / 2.0 - 1.0);  // curvatura
        }
        for (std::size_t k = 0; k < K; ++k) {
            names.push_back(v.factor_name(k));
            load.push_back(k == 0 ? (c == 0 ? 0.6 : 0.4) : 0.0);  // PCAs da mesma curva: correlação zero
        }
        m.curves.push_back(std::move(v));
    }
    std::vector<double> spread(M);
    for (std::size_t j = 0; j < M; ++j) spread[j] = -0.005 + 0.0001 * static_cast<double>(j % 24);
    m.curves.push_back(derived_curve("NTNB", "DI", spread));
    for (std::size_t x = 0; x < z.spots; ++x) {
        ScalarRiskFactors s;
        s.name = x == 0 ? "USDBRL" : (x % 2 ? "EQ" : "CO") + std::to_string(x);
        s.S0 = x == 0 ? 5.4 : 50.0 + 10.0 * static_cast<double>(x % 5);
        s.vol = x == 0 ? 0.16 : 0.22 + 0.02 * static_cast<double>(x % 4);
        s.drift = x == 0 ? RateDifferential("DI", "USD") : Deterministic(0.0);
        names.push_back(s.name);
        load.push_back(x == 0 ? 0.5 : x % 2 ? -0.5 : 0.3);
        m.scalars.push_back(std::move(s));
    }
    std::vector<double> C(names.size() * names.size());
    for (std::size_t i = 0; i < names.size(); ++i)
        for (std::size_t j = 0; j < names.size(); ++j) C[i * names.size() + j] = i == j ? 1.0 : load[i] * load[j];
    m.corr = CorrelationData(names, std::move(C));
    return m;
}

inline Csa csa(CsaKind k, double scale = 1.0) {
    Csa c;
    c.threshold_cpty = c.threshold_own = 2e6 * scale;
    c.mpor_days = 10;
    if (k == CsaKind::Mta) c.mta_cpty = c.mta_own = 1e6 * scale;
    return c;
}

// Trades em rodízio, em 2 netting sets. O 1o usa `kind`; o 2o fica sem CSA, exceto o seu
// primeiro trade, que tem um CSA próprio (só threshold) quando kind != None.
inline std::vector<GenericNettingSet> portfolio(const Size& z, CsaKind kind) {
    std::vector<GenericNettingSet> ns(2);
    ns[0].id = "NS_A";
    ns[1].id = "NS_B";
    ns[1].hazard.values = {0.03, 0.032, 0.034, 0.036, 0.036};
    if (kind != CsaKind::None) ns[0].csa = csa(kind);
    const double N = 1e7;
    for (std::size_t i = 0; i < z.trades; ++i) {
        const std::string id = "T" + std::to_string(i);
        // vencimentos em semestres cheios, de 1 ano até z.years
        const std::size_t half = static_cast<std::size_t>(std::lround(z.years * 2.0));
        // passo coprimo com o número de vencimentos possíveis: senão o rodízio repete sempre os mesmos
        const std::size_t slots = half > 2 ? half - 1 : 1, stride = slots % 7 ? 7 : 5;
        const double T = i == 0 ? z.years : 0.5 * static_cast<double>(2 + (i * stride) % slots);
        const bool rec = i % 3 != 0;
        const std::size_t fam = i % 6, k = i / 6;
        GenericTrade t;
        if (fam == 0 || fam == 1) {
            t = fixed_vs_cdi(id, "DI", 0.145, T, N, rec);
        } else if (fam == 2) {
            t = fixed_vs_cdi(id, "NTNB", 0.14, T, N, rec);
        } else if (fam == 3) {  // swap cambial; as demais curvas entram como curva de desconto
            t = foreign_vs_cdi(id, "DI", "USDBRL", 0.04, T, N / 5.4, N, rec);
        } else if (fam == 4) {
            const std::size_t x = 1 + k % (z.spots - 1);
            const double S0 = 50.0 + 10.0 * static_cast<double>(x % 5);
            const std::string a = (x % 2 ? "EQ" : "CO") + std::to_string(x);
            t = k % 2 ? option_on(id, "DI", a, S0, T, N / S0, true) : forward_on(id, "DI", a, S0, T - 1.0 / 12.0, T, N / S0);
        } else {
            t = k % 2 == 0 ? forward_on(id, "DI", "USDBRL", 5.8, T, T, N / 5.4) : option_on(id, "DI", "USDBRL", 6.0, T, -N / 5.4, false);
        }
        // curvas extras (CURVE2, ...): um fluxo fixo descontado nelas
        if (z.curves > 2) t.flows.push_back({"CURVE" + std::to_string(2 + i % (z.curves - 2)), T, 0.05 * N, "", {}, {}});
        ns[i % 2].trades.push_back(std::move(t));
    }
    if (kind != CsaKind::None && !ns[1].trades.empty()) {
        Csa own = csa(CsaKind::Threshold, 0.25);
        ns[1].trades.front().csa = own;
    }
    if (ns[1].trades.empty()) ns.pop_back();
    return ns;
}

}  // namespace qf::xa::gmc::sample
