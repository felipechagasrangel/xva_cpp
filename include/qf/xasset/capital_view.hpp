#pragma once
// KVA da rodada diária e da cotação (docs/conceitos/kva.md, §6). Não simula: usa a EPE das rodadas oficiais, só nos meses.
//
//  Método de cada netting set: SA-CCR simplificado. Se algum trade dele não tem regra no AddOn, o netting set inteiro vai pela
//  EPE, e `why` diz por quê. Rating sem peso de risco: sem número, e `why` também diz.
//  Os valores saem com custo de 10% ao ano e capital de 8% do RWA. São proporcionais aos dois: a tela muda sem recalcular.

#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "qf/xasset/explain.hpp"

namespace qf::xa::gmc {

inline constexpr double kCapitalCost = 0.10, kCapitalRatio = 0.08;

struct CapitalInput {
    const RatedSet* set = nullptr;
    const SetRun* run = nullptr;
};
struct CapitalRow {
    std::string set, method, why;  // "addon", "epe" ou "none"
    double ead = 0.0;              // de hoje
    double k_ccr = 0.0, k_cva = 0.0;  // capital de hoje
    double ccr = 0.0, cva = 0.0, cva_alone = 0.0;  // KVA. cva: a parte dele no total de `in`; cva_alone: se fosse a única contraparte
};

// Câmbio e commodity, pelo que o mercado declara, e o que estiver em Snapshot::asset_classes. O resto (índice de preços) fica
// sem classe, e o netting set vai pela EPE
inline std::map<std::string, SupervisoryClass> supervisory_classes(const Snapshot& s) {
    const GenericMarket& m = s.market;
    std::map<std::string, SupervisoryClass> o = s.asset_classes;
    for (const auto& x : m.scalars) {
        if (m.commodities.count(x.name)) o[x.name] = SupervisoryClass::Commodity;
        else if (x.name.size() == 6 && x.name.compare(3, 3, "BRL") == 0) o[x.name] = SupervisoryClass::Fx;
    }
    return o;
}

inline std::vector<CapitalRow> capital_rows(const Snapshot& s, const std::vector<CapitalInput>& in, bool all_epe = false) {
    std::vector<CapitalRow> out(in.size());
    GenericResult r;
    std::vector<GenericNettingSet> sets;
    std::vector<std::size_t> at;  // posição de cada um em `out`
    XvaCurves c;
    c.own = s.own;
    CapitalTerms k;
    k.cost = kCapitalCost, k.ratio = kCapitalRatio, k.classes = supervisory_classes(s);
    State s0;
    for (const auto& x : s.market.curves) s0.curve.push_back(x.derived() ? x.spread : x.f0);
    for (const auto& x : s.market.scalars) s0.scalar.push_back(x.S0);
    std::size_t months = 0;
    for (std::size_t i = 0; i < in.size(); ++i) {
        CapitalRow& o = out[i];
        o.set = in[i].set->set.id, o.method = "addon";
        CapitalWeights w;
        try {
            w = corporate_weights(in[i].set->rating);
        } catch (const std::invalid_argument&) {
            o.method = "none", o.why = "rating " + in[i].set->rating + " sem peso de risco";
            continue;
        }
        w.method = CapitalMethod::AddOn;
        if (all_epe) w.method = CapitalMethod::Epe, o.method = "epe";
        else try {
            (void)add_on(in[i].set->set, s.market, s0.scalar, k, 0.0);
        } catch (const NoAddOn& e) {
            w.method = CapitalMethod::Epe, o.method = "epe", o.why = e.what();
        }
        NettingSetResult p;
        p.id = o.set;
        const GenericResult& q = in[i].run->r;
        for (std::size_t e = 0; e + 1 < q.t.size(); ++e)
            if (std::lround(q.t[e] * kDaysPerYear) % kDaysPerBucket == 0) p.epe.push_back(q.sets[0].epe[e]);
        months = std::max(months, p.epe.size());
        const XvaCurves one = in[i].run->engine.xva_curves();
        c.hazard.push_back(one.hazard[0]), c.lgd.push_back(one.lgd[0]), c.survival_weighting = one.survival_weighting;
        r.sets.push_back(std::move(p)), sets.push_back(in[i].set->set), k.weights.push_back(w), at.push_back(i);
    }
    if (at.empty()) return out;
    for (auto& p : r.sets) p.epe.resize(months, 0.0);  // uns vencem antes dos outros
    for (std::size_t m = 0; m <= months; ++m) r.t.push_back(static_cast<double>(m) / 12.0);
    const KvaResult v = kva(r, sets, s.market, s0, c, k);
    for (std::size_t n = 0; n < at.size(); ++n) {
        const KvaSet& q = v.sets[n];
        CapitalRow& o = out[at[n]];
        o.ead = q.ead[0], o.k_ccr = q.k_ccr[0], o.k_cva = q.k_cva[0], o.ccr = q.ccr, o.cva = q.cva, o.cva_alone = q.cva_alone;
    }
    return out;
}

}  // namespace qf::xa::gmc
