#pragma once
// Memória de cálculo de UM netting set: tudo o que é preciso para refazer CVA, DVA, FVA e ColVA fora daqui.
// Refaz a rodada com a mesma semente e guarda, por cenário e data, o desconto D, o valor V e o saldo de cada CSA.
// Ver docs/arquitetura/memoria_de_calculo.md

#include "qf/xasset/explain.hpp"

namespace qf::xa::gmc {

struct AuditRun {
    GenericResult r;
    XvaCurves curves;
    std::vector<std::pair<std::string, Csa>> groups;
    std::vector<std::vector<double>> discount, value;       // [cenário][data de exposição]
    std::vector<std::vector<std::vector<double>>> balance;  // [CSA][cenário][data de exposição]
};

inline AuditRun audit_run(const Snapshot& s, const RatedSet& n, GenericConfig cfg) {
    cfg.pfe = cfg.vega = cfg.path_values = false;
    cfg.trace.resize(cfg.n_paths);
    for (std::size_t p = 0; p < cfg.n_paths; ++p) cfg.trace[p] = p;
    const GenericEngine e = set_engine(s, s.market, n.rating, n.set, cfg);
    AuditRun a;
    a.r = e.run();
    a.curves = e.xva_curves();
    for (const auto& g : e.collateral_groups())
        if (g.set == 0) a.groups.emplace_back(g.name, g.csa);
    a.balance.resize(a.groups.size());
    const std::size_t E = a.r.t.size() - 1, G = a.groups.size();
    std::vector<double> epe(E), ene(E);
    for (const PathDump& d : a.r.traces) {
        std::vector<double> D(E);
        for (std::size_t j = 0, i = 0; j < E; ++j) {
            while (i < d.t_node.size() && d.t_node[i] < d.t[j] - 1e-9) ++i;
            if (i == d.t_node.size() || std::fabs(d.t_node[i] - d.t[j]) > 1e-9) throw std::logic_error("audit_run: data fora da grade");
            D[j] = std::exp(-d.log_b[i]);
            const double x = d.exposure[j];
            (x > 0.0 ? epe : ene)[j] += D[j] * std::fabs(x) / static_cast<double>(cfg.n_paths);
        }
        a.discount.push_back(std::move(D));
        a.value.push_back(d.mtm);
        for (std::size_t g = 0; g < G; ++g) {
            a.balance[g].emplace_back();
            for (std::size_t j = 0; j < E; ++j) a.balance[g].back().push_back(d.margin.at(j * (d.margin.size() / E) + g).after);
        }
    }
    a.r.traces.clear();
    // Com terceiro que extingue ou salto do dólar no default, a média mistura mundos que o cenário exportado não mostra
    double gap = 0.0, size = 1.0;
    for (std::size_t j = 0; j < E; ++j) {
        gap = std::max({gap, std::fabs(epe[j] - a.r.sets[0].epe[j]), std::fabs(ene[j] - a.r.sets[0].ene[j])});
        size = std::max({size, epe[j], ene[j]});
    }
    if (gap > 1e-9 * size)
        throw std::invalid_argument("Netting set " + n.set.id + ": memoria de calculo nao atende extinguisher de terceiro nem salto do dolar no default");
    return a;
}

}  // namespace qf::xa::gmc
