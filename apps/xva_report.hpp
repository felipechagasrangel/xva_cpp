#pragma once
// Do resultado do motor genérico para o JSON lido por tools/plot_xva.py.
// Os números já saem nas unidades de mesa: deltas de curva por +1 bp, de spot por +1% relativo,
// vegas por +1% relativo da vol, e spreads por +1 bp na faixa.

#include <string>
#include <vector>

#include "json_export.hpp"
#include "qf/xasset/generic_mc.hpp"

namespace xva_report {

using namespace qf::xa::gmc;

struct BumpRow {  // híbrido x fita x bump numa direção; [CVA, DVA, FVA, ColVA, MVA]
    std::string name, unit;
    std::vector<double> hybrid, tape, bump;  // tape vazio se a fita não rodou
};
struct MtaRow {  // delta paralelo do DI, por bp, com erro padrão entre sementes
    double mta = 0.0, w = 0.0;
    std::string method;  // "bump", "pathwise", "boundary" ou "trigger"
    double delta = 0.0, se = 0.0;
};
struct Timing {
    std::string name;
    double seconds = 0.0, ram_mb = 0.0;  // ram_mb 0: não medido
    bool projected = false;
};
struct Extra {
    std::string csa_mode;
    double pfe_quantile = 0.95;
    const GenericResult* no_csa = nullptr;  // a mesma carteira sem nenhum CSA
    const GenericResult* vega = nullptr;
    std::vector<Timing> timings;            // [0] só XVA, [1] híbrido
    std::vector<BumpRow> validation;
    std::vector<MtaRow> mta;
};

namespace detail {
using Grad = State GenericResult::*;
using Vega = VolState GenericResult::*;
inline constexpr const char* kKeys[] = {"dcva", "ddva", "dfva", "dcolva", "dmva"};
inline constexpr Grad kGrads[] = {&GenericResult::dcva, &GenericResult::ddva, &GenericResult::dfva, &GenericResult::dcolva, &GenericResult::dmva};
inline constexpr Vega kVegas[] = {&GenericResult::vcva, &GenericResult::vdva, &GenericResult::vfva, &GenericResult::vcolva};  // o MVA não depende de vol

inline std::vector<double> scaled(std::vector<double> v, double k) {
    for (double& x : v) x *= k;
    return v;
}
inline const char* name(MarginStatus s) {
    switch (s) {
        case MarginStatus::Settled: return "settled";
        case MarginStatus::BeforeMpor: return "before_mpor";
        case MarginStatus::OffSchedule: return "off_schedule";
        case MarginStatus::Released: return "released";
        case MarginStatus::Unchanged: return "unchanged";
        case MarginStatus::BlockedByMta: return "blocked_by_mta";
        case MarginStatus::Called: return "called";
    }
    return "";
}
inline void groups(json::Writer& w, const GenericEngine& e) {
    w.key("collateral_groups");
    auto a = w.array();
    for (const auto& g : e.collateral_groups()) {
        auto o = w.object();
        w.key("name") = g.name;
        w.key("netting_set") = e.netting_sets()[g.set].id;
        w.key("threshold_cpty") = g.csa.threshold_cpty;
        w.key("threshold_own") = g.csa.threshold_own;
        w.key("mta_cpty") = g.csa.mta_cpty;
        w.key("mta_own") = g.csa.mta_own;
        w.key("mpor_days") = g.csa.mpor_days;
        w.key("rehypothecation") = g.csa.rehypothecation;
    }
}
inline void meta(json::Writer& w, const GenericEngine& e, const Extra& x) {
    const auto& c = e.config();
    bool reuse = true;
    for (const auto& g : e.collateral_groups()) reuse = reuse && g.csa.rehypothecation;
    std::size_t trades = 0;
    for (const auto& s : e.netting_sets()) trades += s.trades.size();
    w.key("years") = e.node_time(e.n_nodes() - 1);
    w.key("grid") = grid_name(c.grid);
    w.key("n_paths") = c.n_paths;
    w.key("antithetic") = c.antithetic;
    w.key("seed") = c.seed;
    w.key("n_trades") = trades;
    w.key("csa_mode") = x.csa_mode;
    w.key("funding_scope") = c.funding == FundingScope::Portfolio ? "portfolio" : "netting_set";
    w.key("funding_collateral") = c.funding_collateral == FundingCollateral::FromCsa ? "csa" : "none";
    w.key("rehypothecation") = reuse;
    w.key("mta_smooth") = c.mta_smooth;
    w.key("mta_method") = c.mta_method == MtaMethod::Trigger ? "trigger" : "boundary";
    w.key("survival_weighting") = c.survival_weighting;
}
inline void profiles(json::Writer& w, const GenericResult& r) {
    w.key("netting_sets");
    auto a = w.array();
    for (const auto& s : r.sets) {
        auto o = w.object();
        w.key("id") = s.id;
        w.key("cva") = s.cva;
        w.key("dva") = s.dva;
        w.key("colva") = s.colva;
        w.key("mva") = s.mva;
        w.key("epe") = s.epe;
        w.key("ene") = s.ene;
        w.key("pfe") = s.pfe;
    }
}
inline void spread(json::Writer& w, const std::string& kind, const std::string& id, const std::vector<double>& edges,
                   const std::vector<XvaMeasures>& v) {
    auto o = w.object();
    w.key("kind") = kind;
    w.key("netting_set") = id;
    w.key("edges") = edges;
    std::vector<double> m[5];
    for (const auto& x : v) m[0].push_back(x.cva), m[1].push_back(x.dva), m[2].push_back(x.fva()), m[3].push_back(x.colva), m[4].push_back(x.mva);
    for (int k = 0; k < 5; ++k) w.key(kKeys[k]) = m[k];
}
inline void market_deltas(json::Writer& w, const GenericEngine& e, const GenericResult& h) {
    const auto& m = e.market();
    {
        w.key("curves");
        auto a = w.array();
        for (std::size_t c = 0; c < m.curves.size(); ++c) {
            if (!e.curve_active(c)) continue;
            auto o = w.object();
            w.key("curve_name") = m.curves[c].name;
            w.key("is_derived") = m.curves[c].derived();
            w.key("base_curve") = m.curves[m.base_of(c)].name;
            std::vector<double> t;
            for (std::size_t j = 0; j < e.active_buckets(); ++j) t.push_back(static_cast<double>(j) / 12.0);
            w.key("tenors") = t;  // início do balde mensal, em anos
            for (int k = 0; k < 5; ++k) {
                auto d = scaled((h.*kGrads[k]).curve[c], 1e-4);
                d.resize(e.active_buckets());
                w.key(kKeys[k]) = d;
            }
        }
    }
    w.key("spots");
    auto a = w.array();
    for (std::size_t x = 0; x < m.scalars.size(); ++x) {
        if (!e.scalar_active(x)) continue;
        auto o = w.object();
        w.key("name") = m.scalars[x].name;
        w.key("S0") = m.scalars[x].S0;
        for (int k = 0; k < 5; ++k) w.key(kKeys[k]) = (h.*kGrads[k]).scalar[x] * m.scalars[x].S0 * 0.01;
    }
}
inline void market_vegas(json::Writer& w, const GenericEngine& e, const GenericResult& h) {
    const auto& m = e.market();
    w.key("vegas");
    auto v = w.object();
    {
        w.key("factors");  // por balde de prazo d (distância ao vencimento)
        auto a = w.array();
        for (std::size_t c = 0; c < m.curves.size(); ++c)
            for (std::size_t k = 0; e.curve_active(c) && k < m.curves[c].vol.size(); ++k) {
                auto o = w.object();
                w.key("curve_name") = m.curves[c].name;
                w.key("factor") = m.curves[c].factor_name(k);
                for (int q = 0; q < 5; ++q) {
                    std::vector<double> d;
                    for (std::size_t j = 0; j < e.active_buckets(); ++j)
                        d.push_back(q == 4 ? 0.0 : (h.*kVegas[q]).curve[c][k][j] * m.curves[c].vol[k][j] * 0.01);
                    w.key(kKeys[q]) = d;
                }
            }
    }
    w.key("spots");
    auto a = w.array();
    for (std::size_t x = 0; x < m.scalars.size(); ++x) {
        if (!e.scalar_active(x)) continue;
        auto o = w.object();
        w.key("name") = m.scalars[x].name;
        w.key("vol") = m.scalars[x].vol;
        for (int q = 0; q < 5; ++q) w.key(kKeys[q]) = q == 4 ? 0.0 : (h.*kVegas[q]).scalar[x] * m.scalars[x].vol * 0.01;
    }
}
}  // namespace detail

// Relatório da rodada inteira. `h`: resultado do híbrido.
inline void write_report(const std::string& path, const GenericEngine& e, const GenericResult& h, const Extra& x) {
    using namespace detail;
    json::Writer w;
    {
        auto root = w.object();
        w.key("kind") = "report";
        {
            w.key("meta");
            auto o = w.object();
            meta(w, e, x);
            w.key("threads") = h.threads;
            w.key("pfe_quantile") = x.pfe_quantile;
            w.key("seconds_xva") = x.timings.at(0).seconds;
            w.key("seconds_hybrid") = x.timings.at(1).seconds;
            w.key("ram_bytes") = x.timings[1].ram_mb * 1048576.0;
        }
        {
            w.key("summary");
            auto o = w.object();
            w.key("cva") = h.cva;
            w.key("dva") = h.dva;
            w.key("bcva") = h.bcva();
            w.key("fca") = h.fca;
            w.key("fba") = h.fba;
            w.key("fva") = h.fva;
            w.key("colva") = h.colva;
            w.key("mva") = h.mva;
            w.key("total") = h.total();
            if (!h.kva.sets.empty()) {
                w.key("kva") = h.kva.total();
                w.key("kva_ccr") = h.kva.ccr;
                w.key("kva_cva") = h.kva.cva;
                w.key("total_with_kva") = h.total_with_kva();
            }
            w.key("cva_se") = h.cva_se;
            w.key("dva_se") = h.dva_se;
            w.key("fva_se") = h.fva_se;
            w.key("colva_se") = h.colva_se;
        }
        {
            w.key("timeline");
            auto o = w.object();
            w.key("t") = std::vector<double>(h.t.begin(), h.t.end() - 1);  // sem o fim do último intervalo
            w.key("t_pfe") = h.t_pfe;
        }
        if (!h.kva.sets.empty()) {
            const auto& c = e.config().capital;
            w.key("capital");
            auto o = w.object();
            w.key("cost") = c.cost;
            w.key("ratio") = c.ratio;
            w.key("method") = c.method == CapitalMethod::AddOn ? "addon" : "epe";
            w.key("netting_sets");
            auto a = w.array();
            for (const auto& s : h.kva.sets) {
                auto q = w.object();
                w.key("id") = s.id;
                w.key("ccr") = s.ccr;
                w.key("cva") = s.cva;
                w.key("k_ccr") = s.k_ccr;
                w.key("k_cva") = s.k_cva;
            }
        }
        groups(w, e);
        profiles(w, h);
        if (x.no_csa) {
            w.key("without_csa");
            auto o = w.object();
            w.key("cva") = x.no_csa->cva;
            w.key("dva") = x.no_csa->dva;
            w.key("fva") = x.no_csa->fva;
            profiles(w, *x.no_csa);
        }
        {
            w.key("funding");
            auto a = w.array();
            for (const auto& f : h.funding) {
                auto o = w.object();
                w.key("id") = f.id;
                w.key("fca") = f.fca;
                w.key("fba") = f.fba;
                w.key("fva") = f.fva;
                w.key("epe") = f.epe;
                w.key("ene") = f.ene;
            }
        }
        {
            w.key("sensitivities");
            auto o = w.object();
            market_deltas(w, e, h);
            if (x.vega) market_vegas(w, e, *x.vega);
            w.key("spreads");
            auto a = w.array();
            const XvaCurves c = e.xva_curves();
            for (std::size_t n = 0; n < c.hazard.size(); ++n)
                spread(w, "cr01", e.netting_sets()[n].id, c.hazard[n].edges, cr01(h, c, n));
            spread(w, "own_cr01", "", c.own.hazard.edges, own_cr01(h, c));
            spread(w, "ftp01", "", c.fund.borrow.edges, ftp01(h, c));
            spread(w, "col_spread01", "", c.col_rec.edges, col_spread01(h, c));
        }
        w.key("validation");
        auto o = w.object();
        {
            w.key("timings");
            auto a = w.array();
            for (const auto& t : x.timings) {
                auto q = w.object();
                w.key("name") = t.name;
                w.key("seconds") = t.seconds;
                w.key("ram_mb") = t.ram_mb > 0.0 ? t.ram_mb : std::nan("");
                w.key("projected") = t.projected;
            }
        }
        {
            w.key("bumps");
            auto a = w.array();
            for (const auto& b : x.validation) {
                auto q = w.object();
                w.key("factor") = b.name;
                w.key("unit") = b.unit;
                w.key("hybrid") = b.hybrid;
                if (!b.tape.empty()) w.key("tape") = b.tape;
                w.key("bump") = b.bump;
            }
        }
        w.key("mta");
        auto a = w.array();
        for (const auto& r : x.mta) {
            auto q = w.object();
            w.key("mta") = r.mta;
            w.key("method") = r.method;
            w.key("w") = r.w;
            w.key("delta") = r.delta;
            w.key("se") = r.se;
        }
    }
    w.save(path);
}

// Um cenário isolado (dump_path)
inline void write_path(const std::string& path, const GenericEngine& e, const PathDump& d, const std::string& csa_mode) {
    using namespace detail;
    json::Writer w;
    {
        auto root = w.object();
        w.key("kind") = "path";
        {
            w.key("meta");
            auto o = w.object();
            Extra x;
            x.csa_mode = csa_mode;
            meta(w, e, x);
        }
        w.key("scenario") = d.scenario;
        w.key("cva") = d.cva;
        w.key("dva") = d.dva;
        w.key("fva") = d.fva;
        w.key("colva") = d.colva;
        w.key("t") = d.t;
        w.key("t_node") = d.t_node;
        w.key("log_b") = d.log_b;
        const std::size_t N = e.netting_sets().size(), E = d.t.size(), G = E ? d.margin.size() / E : 0;
        {
            w.key("netting_sets");
            auto a = w.array();
            for (std::size_t n = 0; n < N; ++n) {
                auto o = w.object();
                std::vector<double> v, x;
                for (std::size_t i = 0; i < E; ++i) v.push_back(d.mtm[i * N + n]), x.push_back(d.exposure[i * N + n]);
                w.key("id") = e.netting_sets()[n].id;
                w.key("mtm") = v;
                w.key("exposure") = x;
            }
        }
        groups(w, e);
        {
            w.key("margin");  // na ordem de collateral_groups
            auto a = w.array();
            for (std::size_t g = 0; g < G; ++g) {
                auto o = w.object();
                std::vector<std::string> s;
                std::vector<double> v, r, b, f;
                for (std::size_t i = 0; i < E; ++i) {
                    const MarginCall& m = d.margin[i * G + g];
                    s.push_back(name(m.status)), v.push_back(m.v_lag), r.push_back(m.required);
                    b.push_back(m.before), f.push_back(m.after);
                }
                w.key("status") = s;
                w.key("v_lag") = v;
                w.key("required") = r;
                w.key("before") = b;
                w.key("after") = f;
            }
        }
        w.key("spots");
        auto a = w.array();
        std::size_t k = 0;
        for (std::size_t x = 0; x < e.market().scalars.size(); ++x) {
            if (!e.scalar_active(x)) continue;
            auto o = w.object();
            const auto b = d.spots.begin() + static_cast<std::ptrdiff_t>(k++ * d.t_node.size());
            w.key("name") = e.market().scalars[x].name;
            w.key("values") = std::vector<double>(b, b + static_cast<std::ptrdiff_t>(d.t_node.size()));
        }
    }
    w.save(path);
}

}  // namespace xva_report
