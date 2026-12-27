#pragma once
// =============================================================================
//  Visões da carteira além do XVA de hoje. Tudo por netting set, para somar depois
// =============================================================================
//
//    cash_flows    cada pagamento futuro: valor esperado, valor presente e amortização.  soma(pv) = MtM
//    xva_profile   em que período nasce cada pedaço do XVA.                              soma = XVA oficial
//    stress_set    MtM e XVAs com o mercado, o crédito e o funding chocados

#include "qf/xasset/quote.hpp"

namespace qf::xa::gmc {

struct FlowRow {
    std::string trade, indexer;  // PRE, CDI, USDBRL, IPCA, SOFR, ...
    int days = 0;                // dias úteis até o pagamento
    double projected = 0.0;      // em moeda do numerário: E^E[fluxo] = pv / P(0,E)
    double pv = 0.0;
    double amort = 0.0;          // redução do saldo devedor, sem sinal
};

// Cada período de cada perna vira um trade sozinho, e o próprio motor o precifica: opção, convexidade e
// fixing entram como no MtM oficial. O saldo devedor sai da primeira perna CDI; sem ela, amort = 0.
// `client`: o netting set, para o extinguisher do próprio cliente (hazard e salto do câmbio). O valor já conta a chance de extinção.
inline std::vector<FlowRow> cash_flows(const GenericMarket& m, const std::vector<GenericTrade>& trades, const GenericNettingSet* client = nullptr) {
    std::vector<FlowRow> rows;
    std::vector<GenericNettingSet> alone;
    for (const auto& t : trades) {
        if (t.extinguisher && t.extinguisher->own() && !client) throw std::invalid_argument("cash_flows: o trade " + t.id + " pede a hazard do cliente");
        split_periods(t, m.numeraire, [&](GenericTrade x, const std::string& indexer, double T, double amort) {
            GenericNettingSet s;
            s.id = std::to_string(alone.size());
            if (client) s.hazard = client->hazard, s.fx_jump = client->fx_jump;
            s.trades.push_back(std::move(x));
            alone.push_back(std::move(s));
            rows.push_back({t.id, indexer, static_cast<int>(std::lround(T * kDaysPerYear)), 0.0, 0.0, amort});
        });
    }
    if (rows.empty()) return rows;
    GenericConfig cfg;
    cfg.n_paths = 2, cfg.pfe = false, cfg.stable_draws = cfg.event_nodes = true;
    const auto v = GenericEngine(m, std::move(alone), {}, cfg).dump_path(0).mtm;
    const auto& f = m.curves[m.curve(m.numeraire)].f0;
    for (std::size_t k = 0; k < rows.size(); ++k) {
        double I = 0.0;
        for (int d = rows[k].days, b = 0; d > 0; d -= kDaysPerBucket, ++b)
            I += f[std::min<std::size_t>(static_cast<std::size_t>(b), f.size() - 1)] * std::min(d, kDaysPerBucket) / kDaysPerYear;
        rows[k].pv = v[k], rows[k].projected = v[k] * std::exp(I);
    }
    return rows;
}

struct ProfileRow {
    double t0 = 0.0, t1 = 0.0;
    Va4 v{};
    double need = 0.0, excess = 0.0;  // o que se espera captar e o que se espera sobrar no período, x prazo
};
// Um netting set. É a integral do XVA aberta por período, em valor de hoje.
// FVA = soma de borrow(t0) need - lend(t0) excess: com `need` e `excess` guardados, outra curva de FTP não pede simulação.
inline std::vector<ProfileRow> xva_profile(const GenericResult& r, const XvaCurves& c) {
    if (r.sets.size() != 1 || r.funding.size() != 1) throw std::invalid_argument("xva_profile: um netting set por vez");
    const XvaWeights w = xva_weights(r.t, c);
    XvaCurves unit = c;
    unit.fund = {flat_curve(1.0), flat_curve(1.0)};
    const XvaWeights one = xva_weights(r.t, unit);
    const auto &s = r.sets[0];
    const auto &f = r.funding[0];
    std::vector<ProfileRow> out;
    for (std::size_t e = 0; e + 1 < r.t.size(); ++e)
        out.push_back({r.t[e], r.t[e + 1], {w.cva[e] * s.epe[e], w.dva[e] * s.ene[e], w.borrow[e] * f.epe[e] - w.lend[e] * f.ene[e],
                                            w.rec[e] * s.col_rec[e] - w.post[e] * s.col_post[e]},
                       one.borrow[e] * f.epe[e], one.lend[e] * f.ene[e]});
    return out;
}

// Os mesmos cenários para todos os netting sets: `rating_down` piora cada um em um degrau (o último fica).
struct BookShock {
    Shock shock;
    bool rating_down = false;
};
inline std::vector<BookShock> book_shocks(bool commodities = false) {
    std::vector<BookShock> o{{{"Rating de todos um degrau pior"}, true},
            {{"Juros +100 bp", "", 100.0}},
            {{"Juros -100 bp", "", -100.0}},
            {{"Câmbio +10%", "", 0.0, 10.0}},
            {{"Câmbio -10%", "", 0.0, -10.0}},
            {{"Vols +20%", "", 0.0, 0.0, 20.0}},
            {{"Funding +25 bp", "", 0.0, 0.0, 0.0, 25.0}},
            {{"Estresse combinado", "", 200.0, 20.0, 30.0, 50.0}, true},
            {{"Dólar +20% no default do cliente", "", 0.0, 0.0, 0.0, 0.0, 20.0}}};
    if (commodities)
        for (const double x : {20.0, -20.0}) {
            Shock k;
            k.name = x > 0.0 ? "Commodity em US$ +20%" : "Commodity em US$ -20%", k.commodity_pct = x;
            o.push_back({k});
        }
    return o;
}
struct StressRow {
    std::string scenario;
    double mtm = 0.0;
    Va4 v{};
};
// Níveis em cada cenário (a base é a rodada oficial). Rating e funding só reintegram os perfis. O salto no default do
// cliente simula de novo, menos no netting set sem trade em dólar: ali nada muda. A commodity em reais salta com o dólar.
inline bool in_dollar(const GenericNettingSet& s, const std::map<std::string, CommodityInfo>& commodities = {}) {
    auto usd = [&](const auto& f) { return f.scalar == "USDBRL" || commodities.count(f.scalar) > 0; };
    return std::any_of(s.trades.begin(), s.trades.end(), [&](const GenericTrade& t) {
        return std::any_of(t.flows.begin(), t.flows.end(), usd) || std::any_of(t.floats.begin(), t.floats.end(), usd);
    });
}
inline std::vector<StressRow> stress_set(const Snapshot& market, const RatedSet& n, const SetRun& base, GenericConfig cfg) {
    cfg.pfe = cfg.vega = cfg.path_values = false;
    const auto scale = rating_scale(market);
    const auto at = std::find(scale.begin(), scale.end(), n.rating);
    if (at == scale.end()) throw std::invalid_argument("estresse: rating sem curva: " + n.rating);
    const std::string down = at + 1 == scale.end() ? *at : *(at + 1);
    std::vector<StressRow> out;
    const bool dollar = in_dollar(n.set, market.market.commodities);
    for (const auto& k : book_shocks(!market.market.commodities.empty())) {
        const Snapshot s = shocked(market, k.shock);
        const GenericEngine e = set_engine(s, s.market, k.rating_down ? down : n.rating, dollar ? with_default_jump(n.set, k.shock) : n.set, cfg);
        const bool jump = k.shock.default_fx_pct != 0.0 && dollar;
        out.push_back({k.shock.name, e.dump_path(0).mtm[0], k.shock.market() || jump || (k.rating_down && credit_dependent(n.set)) ? va4(e.run()) : va4(integrate(base.r, e.xva_curves()).total)});
    }
    return out;
}

}  // namespace qf::xa::gmc
