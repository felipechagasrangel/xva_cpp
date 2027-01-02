// KVA (gmc/capital.hpp): a conta à mão de docs/conceitos/kva.md, o AddOn por produto, e reintegrar sem simular.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>

#include "qf/xasset/generic_mc.hpp"
#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/generic_mc_sample.hpp"
#include "qf/xasset/quote.hpp"

using namespace qf::xa::gmc;

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "[ OK  ]" : "[FALHOU]", what.c_str());
    if (!ok) ++g_failures;
}
static std::string fmt(const char* f, double a, double b = 0.0, double c = 0.0) {
    char s[300];
    std::snprintf(s, sizeof s, f, a, b, c);
    return s;
}
static double gap(double a, double b) { return std::fabs(a - b) / (1e-12 + std::fabs(b)); }
template <class F>
static bool refuses(F&& f, const std::string& word) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        return std::string(e.what()).find(word) != std::string::npos;
    }
    return false;
}

static void by_hand() {  // docs/conceitos/kva.md, seção 4: um swap de 100 milhões, 3 anos, três datas
    GenericMarket m;
    m.numeraire = "DI";
    m.curves.resize(1);
    m.curves[0].name = "DI", m.curves[0].f0.assign(36, 0.10);
    State s0;
    s0.curve = {m.curves[0].f0};
    GenericNettingSet n;
    n.id = "N", n.trades = {fixed_vs_cdi("swap", "DI", 0.10, 3.0, 1e8, true)};
    GenericResult r;
    r.t = {0.0, 1.0, 2.0, 3.0};
    r.sets.resize(1);
    r.sets[0].id = "N", r.sets[0].epe = {0.4e6, 1.0e6, 0.5e6};
    XvaCurves c;
    c.hazard = {flat_curve(0.0)}, c.lgd = {0.6};
    CapitalTerms k;
    k.cost = 0.10, k.weights = {corporate_weights("BBB")};
    const KvaResult a = kva(r, {n}, m, s0, c, k);
    check(std::fabs(a.ccr - 15960.0) < 1e-6 && std::fabs(a.cva - 11392.2) < 0.05 && gap(a.sets[0].ead[1], 1.4e6) < 1e-14 && gap(a.sets[0].k_ccr[1], 84000.0) < 1e-14,
          fmt("conta a mao, EAD pela EPE: KVA de CCR %.2f e de CVA %.2f", a.ccr, a.cva));
    k.method = CapitalMethod::AddOn;
    const KvaResult b = kva(r, {n}, m, s0, c, k);
    check(std::fabs(b.ccr - 38247.6) < 0.05 && std::fabs(b.cva - 30595.7) < 0.05 && std::fabs(b.sets[0].ead[0] - 2510088.0) < 1.0,
          fmt("conta a mao, SA-CCR simplificado: KVA de CCR %.2f e de CVA %.2f", b.ccr, b.cva));
    c.hazard = {flat_curve(0.05)}, c.own.hazard = flat_curve(0.02);
    k.method = CapitalMethod::Epe;
    double hand = 0.0;
    for (int e = 0; e < 3; ++e) hand += 0.10 * 0.08 * 0.75 * 1.4 * r.sets[0].epe[e] * std::exp(-0.07 * e);
    const KvaResult alive = kva(r, {n}, m, s0, c, k);
    c.survival_weighting = false;
    check(gap(alive.ccr, hand) < 1e-14 && gap(kva(r, {n}, m, s0, c, k).ccr, a.ccr) < 1e-14, "sobrevivencia dos dois lados pondera o capital; desligada, peso 1");
}

static void add_ons() {
    const auto m = sample::market({});
    std::vector<double> spot;
    for (const auto& x : m.scalars) spot.push_back(x.S0);
    const double fx = spot[0], eq = spot[1];
    CapitalTerms k;
    k.classes = {{"USDBRL", SupervisoryClass::Fx}, {"EQ1", SupervisoryClass::Equity}, {"CO2", SupervisoryClass::Commodity}};
    auto on = [&](std::vector<GenericTrade> t, double at = 0.0, std::optional<qf::xa::Csa> csa = {}) {
        GenericNettingSet n;
        n.id = "N", n.trades = std::move(t), n.csa = csa;
        return add_on(n, m, spot, k, at);
    };
    auto ndf = [&](const char* id, double q, double T = 2.0) { return forward_on(id, "DI", "USDBRL", 5.5, T, T, q); };
    const double one = 0.04 * 1e6 * fx;
    check(gap(on({ndf("a", 1e6)}), one) < 1e-14 && gap(on({ndf("a", 1e6)}, 1.75), one * 0.5) < 1e-14 && on({ndf("a", 1e6)}, 2.0) == 0.0,
          "NDF: 4% do notional; a tres meses do fim, metade; vencido, zero");
    check(on({ndf("a", 1e6), ndf("b", -1e6, 1.5)}) < 1e-9 && gap(on({ndf("a", 1e6), ndf("b", -4e5)}), 0.6 * one) < 1e-12, "comprado e vendido no mesmo par se compensam");
    qf::xa::Csa csa;
    csa.mpor_days = 0;
    const double floor = on({ndf("a", 1e6)}, 0.0, csa);
    csa.mpor_days = 20;
    check(gap(floor, one * 1.5 * std::sqrt(10 / 252.0)) < 1e-14 && gap(on({ndf("a", 1e6)}, 0.0, csa), one * 1.5 * std::sqrt(20 / 252.0)) < 1e-14,
          "com CSA: 1,5 x raiz do MPOR, com piso regulatorio de 10 dias");
    const double K = 6.0, T = 0.9, sd = 0.15 * std::sqrt(T), d1 = std::log(fx / K) / sd + 0.5 * sd, call = 0.5 * std::erfc(-d1 / std::sqrt(2.0));
    const GenericTrade c = option_on("c", "DI", "USDBRL", K, T, 1e6, true), p = option_on("p", "DI", "USDBRL", K, T, -1e6, false);
    check(gap(on({c}), one * call * std::sqrt(T)) < 1e-12 && gap(on({c, p}), one * std::sqrt(T)) < 1e-12, "opcao: delta regulatorio; call comprada + put vendida = NDF");
    check(gap(on({forward_on("e", "DI", "EQ1", eq, 2.0, 2.0, -100.0), ndf("a", 1e6)}), one + 0.32 * 100.0 * eq) < 1e-12, "ativos de classes diferentes somam, sem compensar");
    GenericTrade sw = fixed_vs_cdi("s", "DI", 0.14, 4.0, 1e7, true);
    const double d4 = (1.0 - std::exp(-0.2)) / 0.05, d2 = (1.0 - std::exp(-0.1)) / 0.05;
    check(gap(on({sw}), 0.005 * 1e7 * d4) < 1e-12 && gap(on({sw, fixed_vs_cdi("t", "DI", 0.14, 2.0, 1e7, false)}), 0.005 * 1e7 * (d4 - d2)) < 1e-12, "swap de juros: 0,5% x notional x duracao, e o contrario abate");
    sw.cdi[0].amort.assign(sw.cdi[0].pay_dates.size(), 1e7 / static_cast<double>(sw.cdi[0].pay_dates.size()));
    const double left = 1.0 - static_cast<double>(std::count_if(sw.cdi[0].pay_dates.begin(), sw.cdi[0].pay_dates.end(), [](double x) { return x <= 2.0 + 1e-9; })) / static_cast<double>(sw.cdi[0].pay_dates.size());
    check(gap(on({sw}, 2.0), 0.005 * 1e7 * left * d2) < 1e-12 && left <= 0.5, fmt("swap que amortiza: so o saldo que resta (%.0f%% em 2 anos)", 100 * left));
    GenericTrade bar = c;
    bar.flows[0].barrier = Barrier{7.0, true, false, false, false};
    check(refuses([&] { on({bar}); }, "barreira") && refuses([&] { k.classes.clear(), on({ndf("a", 1e6)}); }, "USDBRL sem classe"), "produto sem regra e ativo sem classe param com erro");
}

static void engine() {
    sample::Size z;
    const auto m = sample::market(z);
    auto sets = sample::portfolio(z, sample::CsaKind::Mta);
    GenericConfig off;
    off.n_paths = 1000, off.pfe = false, off.own.hazard = flat_curve(0.015);
    GenericConfig cfg = off;
    cfg.capital.cost = 0.10, cfg.capital.weights = {corporate_weights("BBB"), corporate_weights("BB")};
    for (const auto& x : m.scalars)
        cfg.capital.classes[x.name] = x.name == "USDBRL" ? SupervisoryClass::Fx : x.name[0] == 'E' ? SupervisoryClass::Equity : SupervisoryClass::Commodity;
    const GenericResult r0 = GenericEngine(m, sets, {}, off).run();
    for (const auto method : {CapitalMethod::Epe, CapitalMethod::AddOn}) {
        const std::string name = method == CapitalMethod::Epe ? "EPE: " : "SA-CCR simplificado: ";
        cfg.capital.method = method;
        const GenericEngine e(m, sets, {}, cfg);
        const GenericResult r = e.run();
        check(r0.kva.total() == 0.0 && r0.kva.sets.empty() && r.cva == r0.cva && r.fva == r0.fva && r.total() == r0.total() && r.kva.total() > 0.0, name + "gamma zero da KVA zero, e ligar nao muda os outros VAs nem o total");
        auto again = [&](const GenericConfig& c, const std::vector<GenericNettingSet>& s) { return GenericEngine(m, s, {}, c).run(); };
        double d = 0.0;
        for (int i = 0; i < 4; ++i) {  // reintegrar = rodar tudo de novo
            GenericConfig c = cfg;
            auto s = sets;
            if (i == 0) c.capital.cost = 0.13;
            if (i == 1) c.capital.ratio = 0.105;
            if (i == 2) s[1].hazard = flat_curve(0.08);
            if (i == 3) c.capital.weights[0] = corporate_weights("B");
            const GenericEngine q(m, s, {}, c);
            d = std::max(d, gap(kva(r, s, m, q.state(), q.xva_curves(), c.capital).total(), again(c, s).kva.total()));
        }
        check(d < 1e-14, name + fmt("gamma, capital, credito e rating novos sem simular = rodada completa (%.0e)", d));
        GenericConfig twice = cfg, worse = cfg;
        twice.capital.cost = 0.20, worse.capital.weights[0] = corporate_weights("BB");
        auto bare = sets;
        bare[0].csa.reset();
        check(gap(again(twice, sets).kva.total(), 2.0 * r.kva.total()) < 1e-14 && again(worse, sets).kva.sets[0].total() > r.kva.sets[0].total() && again(cfg, bare).kva.sets[0].ccr > 1.2 * r.kva.sets[0].ccr,
              name + fmt("dobrar gamma dobra; rating pior aumenta; o CSA reduz o CCR de %.0f para %.0f", again(cfg, bare).kva.sets[0].ccr, r.kva.sets[0].ccr));
        double euler = 0.0, alone = 0.0;
        for (const auto& q : r.kva.sets) euler += q.cva, alone += q.cva_alone;
        auto single = cfg;
        single.capital.weights.resize(1);
        const GenericResult lone = again(single, {sets[0]});
        check(gap(euler, r.kva.cva) < 1e-14 && r.kva.cva < alone && gap(lone.kva.cva, lone.kva.sets[0].cva_alone) < 1e-13, name + fmt("CVA regulatorio: as partes somam %.0f, menos que %.0f separados; sozinho, nada muda", euler, alone));
    }
    cfg.capital.weights.pop_back();
    check(refuses([&] { GenericEngine(m, sets, {}, cfg).run(); }, "por netting set") && refuses([] { corporate_weights("XYZ"); }, "XYZ"), "falta de peso ou rating desconhecido param com erro");
}

static void diversification() {  // três contrapartes iguais: S raiz(9 rho^2 + 3 (1 - rho^2)) x a parte de uma
    GenericMarket m;
    m.numeraire = "DI", m.curves.resize(1), m.curves[0].name = "DI", m.curves[0].f0.assign(12, 0.1);
    State s0;
    s0.curve = {m.curves[0].f0};
    GenericNettingSet n;
    n.id = "N", n.trades = {fixed_vs_cdi("s", "DI", 0.1, 1.0, 1e7, true)};
    GenericResult r;
    r.t = {0.0, 1.0}, r.sets.resize(3);
    for (auto& q : r.sets) q.epe = {1e6};
    XvaCurves c;
    c.hazard.assign(3, flat_curve(0.03));
    CapitalTerms k;
    k.cost = 0.1, k.weights.assign(3, corporate_weights("BB"));
    const KvaResult a = kva(r, {n, n, n}, m, s0, c, k);
    const double one = 0.1 * 0.65 * 0.12 * 1e6 * supervisory_duration(1.0);
    check(gap(a.cva, one * std::sqrt(9 * 0.25 + 3 * 0.75)) < 1e-13 && gap(a.sets[1].cva, a.cva / 3) < 1e-13 && gap(a.sets[0].cva_alone, one) < 1e-13, fmt("tres contrapartes iguais: %.0f de capital de CVA, contra %.0f sem diversificar", a.cva, 3 * one));
}

static void speed() {
    sample::Size z;
    z.years = 25.0, z.trades = 20;
    const auto m = sample::market(z);
    const auto sets = sample::portfolio(z, sample::CsaKind::Threshold);
    GenericConfig cfg;
    cfg.n_paths = 2000, cfg.pfe = false;
    const GenericEngine e(m, sets, {}, cfg);
    const GenericResult r = e.run();
    CapitalTerms k;
    k.cost = 0.1, k.method = CapitalMethod::AddOn, k.weights = {corporate_weights("BBB"), corporate_weights("BB")};
    for (const auto& x : m.scalars)
        k.classes[x.name] = x.name == "USDBRL" ? SupervisoryClass::Fx : x.name[0] == 'E' ? SupervisoryClass::Equity : SupervisoryClass::Commodity;
    double best = 1e9;
    for (int i = 0; i < 5; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        const double v = kva(r, sets, m, e.state(), e.xva_curves(), k).total();
        best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        if (!(v > 0.0)) best = 1e9;
    }
    check(best < 0.05 * r.seconds, fmt("25 anos: KVA em %.2f ms, contra %.0f ms da simulacao (%.2f%%)", 1e3 * best, 1e3 * r.seconds, 100.0 * best / r.seconds));
}

static void screens() {  // capital_view.hpp: o que a rodada diária grava e o que a cotação mostra
    sample::DailyBooks world({5, 3}, 11);
    Snapshot s = world.now();
    s.pfe.reset();
    const GenericConfig cfg = sample::daily_config(400);
    std::vector<SetRun> runs;
    std::vector<const RatedSet*> sets;
    for (const auto& b : s.books)
        for (const auto& n : b.sets) sets.push_back(&n), runs.push_back(official_run(s, n, cfg));
    std::vector<CapitalInput> bank;
    for (std::size_t i = 0; i < sets.size(); ++i) bank.push_back({sets[i], &runs[i]});
    const auto rows = capital_rows(s, bank);
    double ccr = 0.0, sum = 0.0, alone = 0.0;
    bool addon = true;
    for (std::size_t i = 0; i < sets.size(); ++i) {  // cada um contra o KVA do motor, rodando sozinho
        GenericConfig c = cfg;
        c.pfe = false;
        c.capital.cost = kCapitalCost, c.capital.ratio = kCapitalRatio, c.capital.method = CapitalMethod::AddOn;
        c.capital.weights = {corporate_weights(sets[i]->rating)};
        for (const auto& [name, k] : supervisory_classes(s)) c.capital.classes[name] = k;
        const KvaResult v = set_engine(s, s.market, sets[i]->rating, sets[i]->set, c).run().kva;
        ccr = std::max({ccr, gap(rows[i].ccr, v.ccr), gap(rows[i].cva_alone, v.cva)});
        sum += rows[i].cva, alone += rows[i].cva_alone, addon = addon && rows[i].method == "addon" && rows[i].why.empty();
    }
    check(addon && ccr < 1e-12, fmt("rodada diaria: %.0f netting sets, cada um igual ao KVA do motor (%.0e)", double(sets.size()), ccr));
    check(sum < 0.8 * alone, fmt("o capital de CVA diversifica entre todas as carteiras: %.0f, contra %.0f separados", sum, alone));
    const double fx = s.market.scalars[s.market.scalar("USDBRL")].S0;
    RatedSet odd = *sets[0], rated = *sets[1];
    odd.set.trades.push_back(option_on("B", "DI", "USDBRL", fx, 1.0, 1e5, true));
    odd.set.trades.back().flows[0].barrier = Barrier{fx * 1.5, true, false, false, false};
    rated.rating = "XX";
    const auto mixed = capital_rows(s, {{&odd, &runs[0]}, {&rated, &runs[1]}, bank[2]});
    check(mixed[0].method == "epe" && mixed[0].why.find("trade B") != std::string::npos && gap(mixed[0].ead, 1.4 * runs[0].r.sets[0].epe[0]) < 1e-12 && mixed[1].method == "none" && mixed[1].ccr == 0.0 &&
              mixed[1].why.find("XX") != std::string::npos && gap(mixed[2].ccr, rows[2].ccr) < 1e-14,
          "barreira leva o netting set dela para a EPE, e rating sem peso fica sem numero, os dois com o motivo; os outros nao mudam");
    Snapshot blind = s;
    blind.asset_classes.clear();
    bool named = false;
    for (const auto& r : capital_rows(blind, bank)) named = named || (r.method == "epe" && r.why == "ativo EQ1 sem classe regulatoria");
    check(named, "ativo sem classe declarada: EPE, com o nome dele no motivo");
    const QuoteTrade plain{forward_on("NOVO", "DI", "USDBRL", fx, 2.0, 2.0, 1e6), "NDF", 1e6 * fx, 2.0};
    QuoteTrade bar{option_on("NOVO", "DI", "USDBRL", fx, 1.0, 1e6, true), "Call", 1e6 * fx, 1.0};
    bar.trade.flows[0].barrier = Barrier{fx * 1.5, true, false, false, false};
    const Quote a = price_quote(s, *sets[0], {plain}, cfg, {}), b = price_quote(s, *sets[0], {bar}, cfg, {});
    check(a.capital_before.method == "addon" && a.capital_after.method == "addon" && gap(a.capital_before.ccr, rows[0].ccr) < 1e-9 && a.capital_after.ead != a.capital_before.ead && b.capital_before.method == "epe" && b.capital_after.method == "epe",
          "cotacao: o antes e o da rodada, e antes e depois usam sempre o mesmo metodo");
}

int main() {
    try {
        by_hand(), add_ons(), engine(), diversification(), speed(), screens();
    } catch (const std::exception& e) {
        check(false, e.what());
    }
    std::printf(g_failures ? "\n%d FALHA(S)\n" : "\nTUDO OK (%d falhas)\n", g_failures);
    return g_failures != 0;
}
