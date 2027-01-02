// Testes da cotação incremental (quote.hpp).
#include <cmath>
#include <cstdio>
#include <string>

#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/quote.hpp"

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
static bool near4(const Vas& a, const Vas& b, double tol) {
    double d = 0.0, m = 1.0;
    for (std::size_t k = 0; k < a.size(); ++k) d = std::max(d, std::fabs(a[k] - b[k])), m = std::max(m, std::fabs(a[k]));
    return d <= tol * m;
}

int main() {
    const sample::DailyBooks w({4}, 11);
    const Snapshot& s = w.now();
    const GenericConfig cfg = sample::daily_config(2000);
    const auto& sets = s.books[0].sets;
    std::size_t free = 0, csa = 0;
    while (sets[free].set.csa) ++free;
    while (!sets[csa].set.csa) ++csa;
    const double T = 700.0 / kDaysPerYear;
    const QuoteTrade fresh{fixed_vs_cdi("Q1", "DI", 0.145, T, 2e7, true), "Pre x CDI", 2e7, T};
    const auto shocks = standard_shocks(s, sets[free].rating);

    const Quote q = price_quote(s, sets[free], {fresh}, cfg, shocks);
    check(std::fabs(q.fva.mean - q.incremental()[2]) < 1e-8 * std::fabs(q.after[2]), "media dos FVAs por cenario = FVA incremental do motor");
    bool ordered = q.fva.values.front() < q.fva.mean && q.fva.mean < q.fva.values.back();
    double mass = 0.0;
    for (std::size_t k = 1; k < q.fva.values.size(); ++k) ordered = ordered && q.fva.values[k - 1] <= q.fva.values[k];
    for (double b : q.fva.bins) mass += b;
    check(ordered && std::fabs(mass - 1.0) < 1e-9, "percentis em ordem, com a media dentro; histograma soma 1");
    {  // PFE antes, depois e isolado = tres rodadas separadas
        const auto run = [&](std::vector<GenericTrade> t) {
            RatedSet n = sets[free];
            n.set.trades = std::move(t);
            auto v = official_run(s, n, cfg).r.sets[0].pfe;
            v.resize(q.t.size(), 0.0);
            return v;
        };
        auto all = sets[free].set.trades;
        const auto old = all;
        all.push_back(fresh.trade);
        check(q.pfe_before == run(old) && q.pfe_after == run(all) && q.pfe_alone == run({fresh.trade}), "PFE antes, depois e isolado = tres rodadas separadas");
        double worst = 0.0;  // o quantil de cada data nao soma, mas o espelho tem de zerar o efeito
        const QuoteTrade m{fixed_vs_cdi("Q2", "DI", 0.145, T, 2e7, false), "Pre x CDI", 2e7, T};
        const Quote z = price_quote(s, sets[free], {fresh, m}, cfg, {});
        for (std::size_t e = 0; e < z.t.size(); ++e) worst = std::max(worst, std::fabs(z.pfe_after[e] - z.pfe_before[e]));
        check(worst < 1.0, "trade e espelho: o PFE do netting set nao muda");
    }
    {  // CSA: idem, com a chamada de margem do netting set inteiro
        const Quote k = price_quote(s, sets[csa], {fresh}, cfg, {});
        check(std::fabs(k.fva.mean - k.incremental()[2]) < 1e-8 * std::max(1.0, std::fabs(k.after[2])) && total(k.incremental()) < total(k.alone) + 1e6,
              "com CSA, a media tambem confere");
    }
    {  // cliente novo: incremental = isolado = a carteira so com o trade
        RatedSet n;
        n.set.id = "N";
        n.rating = "A";
        const Quote k = price_quote(s, n, {fresh}, cfg, {});
        check(near4(k.incremental(), k.alone, 0.0) && k.pfe_alone == k.pfe_after && k.before == Vas{}, "cliente novo: incremental = isolado");
    }
    {  // netting: o espelho de um trade existente quase zera, e o par (novo, espelho) nao muda nada
        const QuoteTrade mirror{fixed_vs_cdi("Q2", "DI", 0.145, T, 2e7, false), "Pre x CDI", 2e7, T};
        const Quote k = price_quote(s, sets[free], {fresh, mirror}, cfg, shocks);
        check(near4(k.incremental(), {}, 1e-6) && std::fabs(k.mtm_new) < 1e-6 && std::fabs(k.fva.values.back()) < 1e-6,
              "trade e espelho: incremental, MtM e percentis nulos");
    }
    {  // terceiro com salto do dolar: um trade novo sem tamanho nao pode custar nada, e o risco do novo nao passa do isolado
        Extinguisher x;
        x.name = "T", x.rating = "BB", x.joint = 0.5, x.fx_jump = {"USDBRL", 0.3};
        const double fx = s.market.scalars[s.market.scalar("USDBRL")].S0;
        auto ndf = [&](double notional) {
            QuoteTrade t{forward_on("Q9", "DI", "USDBRL", fx * 1.1, T, T, notional / fx), "NDF", std::max(notional, 1.0), T};
            t.trade.extinguisher = x;
            return t;
        };
        double tiny = 0.0, over = -1e300;
        bool dollars = false;
        for (std::size_t k = 0; k < sets.size(); ++k) {
            const Vas v = price_quote(s, sets[k], {ndf(1e-3)}, cfg, {}).incremental();
            for (double y : v) tiny = std::max(tiny, std::fabs(y));
            for (const auto& t : sets[k].set.trades)
                for (const auto& f : t.flows) dollars = dollars || f.scalar == "USDBRL";
            if (sets[k].set.csa) continue;
            const Quote big = price_quote(s, sets[k], {ndf(2e7)}, cfg, {});
            over = std::max(over, big.incremental()[0] - big.alone[0]);
        }
        check(dollars && tiny < 0.01 && over < 1e-6, fmt("terceiro com salto: trade minusculo custa R$ %.4f; incremental nunca acima do isolado", tiny));
    }
    {  // cenarios baratos (reintegrados) = recalculo completo
        double worst = 0.0;
        for (const auto& x : q.scenarios) {
            const Snapshot z = shocked(s, x.shock);
            RatedSet n = sets[free];
            if (!x.shock.rating.empty()) n.rating = x.shock.rating;
            n.set = with_default_jump(n.set, x.shock);
            const Vas full = price_quote(z, n, {fresh}, cfg, {}).incremental();
            for (std::size_t m = 0; m < 4; ++m) worst = std::max(worst, std::fabs(full[m] - x.incremental[m]) / std::max(1.0, std::fabs(full[m])));
        }
        check(worst < 1e-8, fmt("cenarios = recotacao com o choque aplicado (dif. %.1e)", worst));
        const auto scale = rating_scale(s);
        check(scale.front() == "AAA" && scale.back() == "BB", "escala de rating em ordem de risco");
    }
    {  // sensibilidade incremental x bump do incremental
        Snapshot up = s, dn = s;
        for (double& f : up.market.curves[0].f0) f += 1e-5;
        for (double& f : dn.market.curves[0].f0) f -= 1e-5;
        const double bump = (total(price_quote(up, sets[free], {fresh}, cfg, {}).incremental()) - total(price_quote(dn, sets[free], {fresh}, cfg, {}).incremental())) / 0.2;
        double aad = 0.0;
        for (const auto& r : q.sens_after) aad += r.kind == "curve" && r.factor == "DI" ? total(r.value) : 0.0;
        for (const auto& r : q.sens_before) aad -= r.kind == "curve" && r.factor == "DI" ? total(r.value) : 0.0;
        check(std::fabs(aad / bump - 1.0) < 1e-3, fmt("delta incremental de DI: %.3f contra %.3f por bump", aad, bump));
    }
    {
        auto make = [&](double r) { return fixed_vs_cdi("P", "DI", r, T, 1e7, true, 0.5, 1.0); };
        const double r = par_level(s.market, make, 0.10, cfg);
        GenericNettingSet n;
        n.id = "P", n.trades = {make(r)};
        GenericConfig c = cfg;
        c.n_paths = 2;
        check(std::fabs(GenericEngine(s.market, {n}, {}, c).dump_path(0).mtm[0]) < 1e-3, fmt("par_level zera o MtM (taxa %.4f%%)", 100 * r));
    }
    {  // spread zero -> hazard: devolve a sobrevivencia que gera o spread
        const StepCurve like{{1, 3, 5}, {0, 0, 0, 0}};
        const StepCurve h = hazard_from_spreads({1, 3, 5, 10}, {0.010, 0.014, 0.017, 0.020}, 0.6, like);
        double e = 0.0;
        for (auto [t, sp] : {std::pair{1.0, 0.010}, {3.0, 0.014}, {5.0, 0.017}, {10.0, 0.020}}) e = std::max(e, std::fabs(h.integral(t) * 0.6 / t - sp));
        check(e < 1e-15, "hazard_from_spreads reproduz os spreads nos vertices");
    }
    std::printf(g_failures ? "\n%d FALHA(S)\n" : "\nTUDO OK (%d falhas)\n", g_failures);
    return g_failures != 0;
}
