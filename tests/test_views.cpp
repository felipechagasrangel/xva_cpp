// Visões da carteira (views.hpp): cada uma precisa fechar com o número oficial.
#include <cstdio>
#include <map>
#include <optional>
#include <string>

#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/swap.hpp"
#include "qf/xasset/audit.hpp"
#include "qf/xasset/views.hpp"

using namespace qf::xa::gmc;

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "[ OK  ]" : "[FALHOU]", what.c_str());
    if (!ok) ++g_failures;
}
static std::string fmt(const char* f, double a, double b = 0.0) {
    char s[256];
    std::snprintf(s, sizeof s, f, a, b);
    return s;
}
static double v0(const GenericMarket& m, const std::vector<GenericTrade>& t) {
    GenericConfig c;
    c.n_paths = 2, c.stable_draws = c.event_nodes = true;
    GenericNettingSet n;
    n.id = "N", n.trades = t;
    return GenericEngine(m, {n}, {}, c).dump_path(0).mtm[0];
}

static int run(const std::string& data) {
    {  // swaps longos reais, no início e com um período e fixings já correndo
        const GenericMarket m = read_market(data + "/mercado_2026-12-23.txt").market;
        double gap[2] = {}, am = 0.0;
        std::size_t rows = 0;
        const auto cases = read_swaps(data + "/casos_swaps.txt");
        for (const auto& w : cases) {
            std::optional<GenericTrade> t = w.trade();
            GenericMarket mk = m;
            for (int k = 0; k < 2 && t; ++k) {
                double pv = 0.0, size = 0.0, a = 0.0;
                bool order = true;
                for (const auto& f : cash_flows(mk, {*t})) pv += f.pv, size += std::fabs(f.pv), a += f.amort, order &= f.days > 0, ++rows;
                gap[k] = std::max(gap[k], order ? std::fabs(pv - v0(mk, {*t})) / size : 1.0);
                if (k == 0 && !t->cdi.empty()) am = std::max(am, std::fabs(a / std::fabs(t->cdi[0].notional) - 1.0));
                const GenericMarket next = roll_market(mk, 35);
                t = age(*t, 35, next, mk), mk = next;
            }
        }
        check(cases.size() == 15 && gap[0] < 1e-9 && gap[1] < 1e-9, fmt("15 swaps, %.0f fluxos: soma dos valores presentes = MtM, hoje e 35 dias depois (%.0e)", double(rows), std::max(gap[0], gap[1])));
        check(am < 1e-9, "amortizacoes somam o notional");
    }
    {  // conta à mão: valor esperado de um fluxo fixo é o próprio fluxo; CDI de um período = saldo x (1/P - 1)
        GenericMarket m;
        m.numeraire = "DI";
        CurveRiskFactors di;
        di.name = "DI", di.h = 1.0 / 12.0, di.f0.assign(24, 0.12), di.vol.assign(1, std::vector<double>(24, 0.0));
        m.curves = {di};
        m.corr = CorrelationData({"DI#0"}, {{1.0}});
        GenericTrade t;
        t.id = "T", t.flows = {{"DI", 1.0, 100.0, "", {}, {}}};
        const auto f = cash_flows(m, {t});
        check(f.size() == 1 && f[0].days == 252 && f[0].indexer == "PRE" && std::fabs(f[0].projected - 100.0) < 1e-9 && std::fabs(f[0].pv - 100.0 * std::exp(-0.12)) < 1e-9,
              "fluxo fixo: projetado = 100, presente = 100 x exp(-0,12)");
        GenericTrade c;
        GenericCdiLeg l;
        l.notional = 100.0, l.pay_dates = {0.5, 1.0}, l.amort = {40.0, 60.0};
        c.id = "C", c.cdi = {l};
        const auto g = cash_flows(m, {c});
        const double j = std::exp(0.06) - 1.0;
        check(g.size() == 2 && std::fabs(g[0].projected - (100.0 * j + 40.0)) < 1e-8 && std::fabs(g[1].projected - (60.0 * j + 60.0)) < 1e-8 && g[0].amort == 40.0 && g[1].amort == 60.0,
              "CDI com amortizacao: juros sobre o saldo mais a parcela");
    }
    sample::DailyBooks w({3}, 11);
    for (int d = 0; d < 3; ++d) w.next();
    const Snapshot& s = w.now();
    const GenericConfig cfg = sample::daily_config(500);
    double ftp = 0.0;
    double profile = 0.0, reuse = 0.0, pure = 0.0, none = 0.0, up = 0.0, down = 0.0;
    int dollars = 0, others = 0;
    bool order = true, limits = true;
    for (const auto& n : s.books[0].sets) {
        const SetRun base = official_run(s, n, cfg);
        Va4 sum{};
        double t = 0.0;
        for (const auto& p : xva_profile(base.r, base.engine.xva_curves())) {
            order &= p.t0 == t && p.t1 > p.t0, t = p.t1;
            for (std::size_t i = 0; i < 4; ++i) sum[i] += p.v[i];
        }
        {  // outra curva de FTP: soma sobre o perfil = rodada completa com ela
            Snapshot q = s;
            q.fund = {StepCurve{{0.7, 2.0}, {0.002, 0.031, 0.017}}, StepCurve{{1.3}, {0.009, -0.001}}};
            const auto full = official_run(q, n, cfg);
            double x = 0.0;
            for (const auto& p : xva_profile(base.r, base.engine.xva_curves())) x += q.fund.borrow.at(p.t0) * p.need - q.fund.lend.at(p.t0) * p.excess;
            ftp = std::max(ftp, std::fabs(x - full.v[2]) / (1.0 + std::fabs(full.v[2])));
        }
        for (std::size_t i = 0; i < 4; ++i) profile = std::max(profile, std::fabs(sum[i] - base.v[i]) / (1.0 + std::fabs(base.v[i])));
        limits &= s.pfe_limit.count(n.set.id) == 1;

        // cada cenário contra a rodada completa, do zero
        const auto rows = stress_set(s, n, base, cfg);
        const auto scale = rating_scale(s);
        const std::size_t at = static_cast<std::size_t>(std::find(scale.begin(), scale.end(), n.rating) - scale.begin());
        const auto shocks = book_shocks();
        for (std::size_t k = 0; k < shocks.size(); ++k) {
            RatedSet q = n;
            if (shocks[k].rating_down) q.rating = scale[std::min(at + 1, scale.size() - 1)];
            q.set = with_default_jump(q.set, shocks[k].shock);  // no motor inteiro, mesmo sem trade em dolar
            const SetRun full = official_run(shocked(s, shocks[k].shock), q, cfg);
            for (std::size_t i = 0; i < 4; ++i) reuse = std::max(reuse, std::fabs(full.v[i] - rows[k].v[i]) / (1.0 + std::fabs(full.v[i])));
            const double mtm = base.engine.dump_path(0).mtm[0];
            if (shocks[k].shock.default_fx_pct != 0.0) {
                const double d = rows[k].v[0] - base.v[0];
                if (in_dollar(n.set)) ++dollars, up = std::max(up, d), down = std::min(down, d);
                else ++others, none = std::max(none, std::fabs(d) / (1.0 + base.v[0]));
            }
            if (!shocks[k].shock.market()) pure = std::max(pure, std::fabs(rows[k].mtm - mtm) / (1.0 + std::fabs(mtm)));
        }
    }
    check(order && profile < 1e-10, fmt("XVA por periodo soma o XVA oficial, sem buraco entre periodos (%.0e)", profile));
    {  // memória de cálculo: as matrizes refazem os XVAs, inclusive com um CSA por trade e sem reuso
        double gap = 0.0;
        std::size_t csas = 0;
        for (RatedSet n : s.books[0].sets) {
            if (n.set.trades.size() > 1) {
                qf::xa::Csa c;
                c.threshold_cpty = 1e5, c.id = "A", c.rehypothecation = false;
                n.set.trades[0].csa = c;
                c.threshold_cpty = 0.0, c.id = "B", c.rehypothecation = true;
                n.set.trades[1].csa = c;
            }
            const auto a = audit_run(s, n, cfg);
            const auto full = official_run(s, n, cfg);
            const XvaWeights q = xva_weights(a.r.t, a.curves);
            csas = std::max(csas, a.groups.size());
            double fva = 0.0, cva = 0.0;
            for (std::size_t p = 0; p < a.value.size(); ++p)
                for (std::size_t e = 0; e + 1 < a.r.t.size(); ++e) {
                    double E = a.value[p][e], F = E;
                    for (std::size_t g = 0; g < a.groups.size(); ++g) {
                        const double b = a.balance[g][p][e];
                        E -= b, F -= a.groups[g].second.rehypothecation ? b : std::min(b, 0.0);
                    }
                    const double D = a.discount[p][e] / static_cast<double>(a.value.size());
                    cva += D * std::max(E, 0.0) * q.cva[e], fva += D * F * (F > 0.0 ? q.borrow[e] : q.lend[e]);
                }
            gap = std::max({gap, std::fabs(cva - full.v[0]) / (1.0 + std::fabs(full.v[0])), std::fabs(fva - full.v[2]) / (1.0 + std::fabs(full.v[2]))});
        }
        check(gap < 1e-9 && csas >= 2, fmt("memoria de calculo: D, V e os saldos de ate %.0f CSAs refazem CVA e FVA (%.0e)", double(csas), gap));
        RatedSet j = s.books[0].sets[0];
        for (const auto& n : s.books[0].sets)
            if (in_dollar(n.set)) j = n;
        j.set.fx_jump = {"USDBRL", 0.2};
        bool refused = false;
        try {
            audit_run(s, j, cfg);
        } catch (const std::invalid_argument&) {
            refused = true;
        }
        check(refused, "memoria de calculo recusa salto do dolar no default");
    }
    check(ftp < 1e-9, fmt("FVA de outra curva de FTP pelo perfil = rodada completa com ela (%.0e)", ftp));
    {  // somar a carteira antes do max(.,0) compensa clientes diferentes: o FVA sai menor. So com curva simetrica da no mesmo
        std::vector<GenericNettingSet> all;
        for (const auto& n : s.books[0].sets) all.push_back(n.set), all.back().hazard = s.hazard.at(n.rating);
        double v[2][2];
        for (int sym = 0; sym < 2; ++sym)
            for (int port = 0; port < 2; ++port) {
                GenericConfig c = cfg;
                c.pfe = c.vega = false, c.survival_weighting = false;
                c.funding = port ? FundingScope::Portfolio : FundingScope::NettingSet;
                v[sym][port] = GenericEngine(s.market, all, {flat_curve(0.012), flat_curve(sym ? 0.012 : 0.004)}, c).run().fva;
            }
        check(v[0][1] < v[0][0] && std::fabs(v[1][1] - v[1][0]) < 1e-8 * (1.0 + std::fabs(v[1][0])), fmt("FVA somando os netting sets %.0f; pela matriz da carteira inteira %.0f", v[0][0], v[0][1]) + fmt("; com captacao = aplicacao, %.0f nos dois", v[1][0]));
    }
    check(reuse < 1e-9, fmt("nove cenarios de estresse = rodada completa com o mercado chocado (%.0e)", reuse));
    check(pure < 1e-12, "rating, funding e salto no default nao mexem no MtM");
    check(dollars && others && none < 1e-9 && up > 0.0, fmt("salto no default: CVA muda de %.0f a %+.0f nos netting sets com dolar, e nada nos outros", down, up));
    check(limits, "todo netting set tem limite");
    std::printf(g_failures ? "\n%d FALHA(S)\n" : "\nTUDO OK (%d falhas)\n", g_failures);
    return g_failures != 0;
}

int main(int argc, char** argv) {
    try {
        return run(argc > 1 ? argv[1] : "data");
    } catch (const std::exception& e) {
        std::printf("[FALHOU] %s\n", e.what());
        return 1;
    }
}
