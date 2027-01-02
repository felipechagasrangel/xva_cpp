#pragma once
// SENSIBILIDADES A SPREADS (só com os perfis, sem resimular) e bump.
// Todas devolvem, por faixa da curva, a variação de CADA medida: com survival_weighting, o
// crédito de um lado mexe também nas medidas do outro (e no FVA e no ColVA).

#include <stdexcept>
#include <vector>

#include "qf/xasset/gmc/engine.hpp"

namespace qf::xa::gmc {

namespace detail {
template <class Bump>
std::vector<XvaMeasures> profile_bumps(const GenericResult& r, const XvaCurves& c, std::size_t buckets, Bump&& bump) {
    const XvaMeasures base = integrate(r, c).total;
    std::vector<XvaMeasures> out;
    for (std::size_t b = 0; b < buckets; ++b) {
        XvaCurves k = c;
        bump(k, b);
        out.push_back(integrate(r, k).total - base);
    }
    return out;
}
}  // namespace detail

// +1 bp no spread de CDS da contraparte `set`, com os perfis parados (d lambda = 1 bp / LGD)
inline std::vector<XvaMeasures> cr01(const GenericResult& r, const XvaCurves& c, std::size_t set) {
    return detail::profile_bumps(r, c, c.hazard.at(set).values.size(), [&](XvaCurves& k, std::size_t b) {
        k.hazard[set].values[b] += 1e-4 / k.lgd[set];
    });
}
// +1 bp no nosso spread de CDS (a componente .dva é o DVA01). Não mexe nas curvas de funding.
inline std::vector<XvaMeasures> own_cr01(const GenericResult& r, const XvaCurves& c) {
    return detail::profile_bumps(r, c, c.own.hazard.values.size(),
                                 [](XvaCurves& k, std::size_t b) { k.own.hazard.values[b] += 1e-4 / k.own.lgd; });
}
// +1 bp nas curvas de captação e de aplicação (as duas precisam ter as mesmas faixas)
inline std::vector<XvaMeasures> ftp01(const GenericResult& r, const XvaCurves& c) {
    if (c.fund.borrow.edges != c.fund.lend.edges) throw std::invalid_argument("ftp01: borrow e lend com faixas diferentes");
    return detail::profile_bumps(r, c, c.fund.borrow.values.size(), [](XvaCurves& k, std::size_t b) {
        k.fund.borrow.values[b] += 1e-4;
        k.fund.lend.values[b] += 1e-4;
    });
}
// +1 bp nos spreads de remuneração do colateral recebido e do entregue
inline std::vector<XvaMeasures> col_spread01(const GenericResult& r, const XvaCurves& c) {
    if (c.col_rec.edges != c.col_post.edges)
        throw std::invalid_argument("col_spread01: spreads de colateral com faixas diferentes");
    return detail::profile_bumps(r, c, c.col_rec.values.size(), [](XvaCurves& k, std::size_t b) {
        k.col_rec.values[b] += 1e-4;
        k.col_post.values[b] += 1e-4;
    });
}

// Vega agregada por fator PCA: sum_d dXVA/ds[k][d] * s[k][d], a variação para +100% relativo na vol
// do fator (vezes 0,01: por +1%). Resultado [curva][k].
inline std::vector<std::vector<double>> factor_vega(const VolState& vega, const VolState& vol) {
    std::vector<std::vector<double>> out(vega.curve.size());
    for (std::size_t c = 0; c < vega.curve.size(); ++c)
        for (std::size_t k = 0; k < vega.curve[c].size(); ++k) {
            double s = 0.0;
            for (std::size_t d = 0; d < vega.curve[c][k].size(); ++d) s += vega.curve[c][k][d] * vol.curve[c][k][d];
            out[c].push_back(s);
        }
    return out;
}

struct BumpResult {
    double dcva = 0.0, ddva = 0.0, dfva = 0.0, dcolva = 0.0, dmva = 0.0;
};
// Diferença central na direção `dir`, com as mesmas sementes: [XVA(s + e dir) - XVA(s - e dir)] / 2e
inline BumpResult bump(const GenericEngine& e, const State& dir, double eps) {
    const State s = e.state(), up = axpy(s, eps, dir), dn = axpy(s, -eps, dir);
    const GenericResult a = e.run(SensMode::None, &up), b = e.run(SensMode::None, &dn);
    const double k = 0.5 / eps;
    return {(a.cva - b.cva) * k, (a.dva - b.dva) * k, (a.fva - b.fva) * k, (a.colva - b.colva) * k, (a.mva - b.mva) * k};
}
// O mesmo, na direção `dir` das vols (absolutas). Recompila o motor dos dois lados.
inline BumpResult bump_vol(const GenericEngine& e, const VolState& dir, double eps) {
    const GenericResult a = e.with_vols(dir, eps).run(), b = e.with_vols(dir, -eps).run();
    const double k = 0.5 / eps;
    return {(a.cva - b.cva) * k, (a.dva - b.dva) * k, (a.fva - b.fva) * k, (a.colva - b.colva) * k, (a.mva - b.mva) * k};
}

}  // namespace qf::xa::gmc
