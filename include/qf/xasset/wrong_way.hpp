#pragma once
// =============================================================================
//  Perda se o cliente quebrar, e quanto dela vem de o dólar saltar no default (wrong-way risk)
// =============================================================================
//
//    jump_ladder   o mesmo netting set com vários saltos do dólar no default do cliente:
//                    cva    o CVA inteiro, com aquele salto
//                    loss   a perda se o cliente quebrar HOJE = LGD x max(V(depois do salto) - colateral de hoje, 0)
//
//  CVA de wrong-way risk = cva(salto do netting set) - cva(0). Positivo: o dólar sobe justo quando o cliente quebra e nos
//  deve mais. A perda de hoje é a exposição da primeira data do próprio motor: conta o colateral, o extinguisher e, no
//  CDS, a chance de a referência quebrar junto (aí é uma média, e não a perda de um caso). Ver docs/conceitos/salto_cambio_default.md, §8

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string>
#include <vector>

#include "qf/xasset/explain.hpp"

namespace qf::xa::gmc {

inline constexpr std::array<double, 6> kJumpSizes{-0.20, -0.10, 0.0, 0.10, 0.20, 0.30};

// O netting set tem algo que salta com o dólar? A commodity em reais salta junto.
inline bool in_dollar(const GenericNettingSet& s, const std::map<std::string, CommodityInfo>& commodities = {}) {
    auto usd = [&](const auto& f) { return f.scalar == "USDBRL" || commodities.count(f.scalar) > 0; };
    return std::any_of(s.trades.begin(), s.trades.end(), [&](const GenericTrade& t) {
        return std::any_of(t.flows.begin(), t.flows.end(), usd) || std::any_of(t.floats.begin(), t.floats.end(), usd);
    });
}

struct JumpRow {
    double size = 0.0;      // 0.2 = o dólar sobe 20% no default
    double cva = 0.0, loss = 0.0;
    bool official = false;  // o salto que o netting set usa de verdade
};
struct JumpLadder {
    std::vector<JumpRow> rows;  // em ordem de salto. O oficial entra na ordem, se não for um dos seis
    std::size_t runs = 0;       // simulações feitas: nenhuma para o salto oficial, nem sem trade em dólar
};

inline double default_loss(const GenericResult& r, double lgd) { return lgd * r.sets.at(0).epe.at(0); }

// `base`: a rodada do netting set como ele é. As outras usam os mesmos sorteios, então a diferença é só o salto.
inline JumpLadder jump_ladder(const Snapshot& market, const RatedSet& n, const GenericResult& base, GenericConfig cfg) {
    cfg.pfe = cfg.vega = cfg.path_values = false;
    const double now = n.set.fx_jump.size;
    const std::string fx = n.set.fx_jump.scalar.empty() ? "USDBRL" : n.set.fx_jump.scalar;
    const bool moves = in_dollar(n.set, market.market.commodities);
    auto same = [&](double x) { return std::fabs(x - now) < 1e-12; };
    std::vector<double> sizes(kJumpSizes.begin(), kJumpSizes.end());
    if (std::none_of(sizes.begin(), sizes.end(), same)) sizes.insert(std::upper_bound(sizes.begin(), sizes.end(), now), now);
    JumpLadder o;
    for (const double x : sizes) {
        if (same(x) || !moves) {
            o.rows.push_back({x, base.cva, default_loss(base, n.set.lgd), same(x)});
            continue;
        }
        GenericNettingSet s = n.set;
        s.fx_jump = {fx, x}, s.margin.reset();  // a escada é só do CVA e da perda
        const GenericResult r = set_engine(market, market.market, n.rating, std::move(s), cfg).run();
        o.rows.push_back({x, r.cva, default_loss(r, n.set.lgd), false});
        ++o.runs;
    }
    return o;
}

}  // namespace qf::xa::gmc
