// PFE em mercado proprio (vol historica) e VAs no deles (vol implicita): explain.hpp (RealWorld), generic_mc.hpp (pricing).
#include <cstdio>
#include <filesystem>
#include <functional>

#include "qf/xasset/book_io/group.hpp"
#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/hjm_calibration.hpp"
#include "qf/xasset/hull_white_vol.hpp"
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
static bool throws(const std::function<void()>& f, const char* part) {
    try { f(); } catch (const std::exception& e) { return std::string(e.what()).find(part) != std::string::npos; }
    return false;
}
static double peak(const std::vector<double>& v) { return *std::max_element(v.begin(), v.end()); }
static double black(double F, double K, double sd, double P) {
    const double d = std::log(F / K) / sd + 0.5 * sd;
    return P * (F * aad::normal_cdf(d) - K * aad::normal_cdf(d - sd));
}
static void scale(GenericMarket& m, double k) {
    for (auto& c : m.curves)
        for (auto& row : c.vol)
            for (double& v : row) v *= k;
    for (auto& x : m.scalars) x.vol *= k;
}

int main() try {
    const sample::DailyBooks w({4}, 11);
    Snapshot s = w.now();
    const GenericConfig cfg = sample::daily_config(600);
    const auto& sets = s.books[0].sets;
    Snapshot joint = s;
    joint.pfe.reset();

    {  // mercados iguais: nada muda, digito a digito, em todos os netting sets (com CSA, opcao e datas quebradas)
        bool same = true;
        for (const auto& n : sets) {
            const SetRun a = official_run(joint, n, cfg), b = official_run(s, n, cfg);
            same = same && a.v == b.v && a.r.sets[0].pfe == b.r.sets[0].pfe && !b.r.sets[0].pfe.empty() && a.r.dcva.scalar == b.r.dcva.scalar && a.r.sets[0].epe == b.r.sets[0].epe;
        }
        check(same, "dois mercados iguais: VAs, deltas e PFE identicos aos da simulacao unica");
    }
    RatedSet lin;  // sem opcao
    lin.set.id = "L", lin.rating = "A";
    lin.set.trades = {foreign_vs_cdi("S", "DI", "USDBRL", 0.05, 4.0, 2e6, 1.08e7, true), fixed_vs_cdi("P", "DI", 0.145, 3.0, 1e7, true)};
    {
        GenericMarket calm = s.market;
        scale(calm, 0.6);
        Snapshot h = s, v = s;
        h.pfe = real_world(s.market, calm);
        scale(v.market, 1.3);
        const SetRun base = official_run(s, lin, cfg), a = official_run(h, lin, cfg), b = official_run(v, lin, cfg);
        check(a.v == base.v && a.r.vcva.scalar == base.r.vcva.scalar && peak(a.r.sets[0].pfe) < 0.8 * peak(base.r.sets[0].pfe), "so a vol historica cai: o PFE cai, e nenhum VA ou vega muda");
        check(b.r.sets[0].pfe == base.r.sets[0].pfe && b.r.cva > 1.05 * base.r.cva, "so a vol implicita sobe: o CVA sobe, e o PFE de swaps nao muda");
        const QuoteTrade q{fixed_vs_cdi("Q", "DI", 0.145, 2.0, 2e7, true), "Pre x CDI", 2e7, 2.0};
        const Quote x = price_quote(h, lin, {q}, cfg, {});
        RatedSet all = lin, only = lin;
        all.set.trades.push_back(q.trade), only.set.trades = {q.trade};
        auto fit = [&](std::vector<double> p) { p.resize(x.t.size(), 0.0); return p; };
        check(x.pfe_before == fit(a.r.sets[0].pfe) && x.pfe_after == fit(official_run(h, all, cfg).r.sets[0].pfe) && x.pfe_alone == fit(official_run(h, only, cfg).r.sets[0].pfe),
              "cotacao: PFE antes, depois e isolado saem do mercado do PFE");
        const Snapshot k = shocked(h, {"", "", 0.0, 0.0, 20.0});
        const SetRun y = official_run(k, lin, cfg);
        check(y.r.sets[0].pfe == a.r.sets[0].pfe && y.r.cva > a.r.cva, "choque de vol: mexe no CVA, nao no PFE");
        check(official_run(shocked(h, {"", "", 0.0, 10.0}), lin, cfg).r.sets[0].pfe != a.r.sets[0].pfe, "choque de cambio: mexe tambem no PFE");
    }

    // juros sem vol: o PFE tem formula fechada
    GenericMarket still = s.market;
    for (auto& c : still.curves)
        for (auto& row : c.vol) std::fill(row.begin(), row.end(), 0.0);
    const std::size_t X = still.scalar("USDBRL");
    auto P = [&](const char* c, double a, double b) {
        double y = 0.0;
        const auto& f = still.curves[still.curve(c)].f0;
        for (auto j = std::lround(12 * a); j < std::lround(12 * b); ++j) y += f[static_cast<std::size_t>(j)] / 12.0;
        return std::exp(-y);
    };
    const double T = 2.0, t = 1.0, S0 = still.scalars[X].S0, z = 1.6448536269514722, K = 5.8, Ko = 8.0, hist = 0.11, imp = 0.17;
    GenericMarket va = still, hm = still;
    va.scalars[X].vol = imp, hm.scalars[X].vol = hist;
    GenericConfig big;
    big.n_paths = 60000;
    auto run = [&](GenericTrade trade, bool zero, std::vector<double>* mtm0 = nullptr) {
        RealWorld r = real_world(va, hm);
        r.zero_fx_drift = zero;
        GenericNettingSet n;
        n.id = "N", n.trades = {std::move(trade)};
        const GenericEngine e(simulation_market(va, r), {n}, {}, big);
        if (mtm0) *mtm0 = {e.dump_path(0).mtm[0], GenericEngine(va, {n}, {}, big).dump_path(0).mtm[0]};
        const auto out = e.run();
        return out.sets[0].pfe[12];
    };
    const double carry = P("USD", 0, t) / P("DI", 0, t), later = P("USD", t, T) / P("DI", t, T), up = std::exp(-0.5 * hist * hist * t + hist * std::sqrt(t) * z);
    for (const bool zero : {false, true}) {
        const double St = S0 * (zero ? 1.0 : carry) * up;
        std::vector<double> v0;
        const double ndf = run(forward_on("F", "DI", "USDBRL", K, T, T, 1e6), zero, &v0), exact = 1e6 * P("DI", t, T) * (St * later - K);
        check(std::fabs(ndf / exact - 1.0) < 0.02 && std::fabs(v0[0] - v0[1]) < 1e-6, std::string("NDF, drift ") + (zero ? "zero" : "do diferencial") + fmt(": PFE em 1 ano %.0f x %.0f (fechada); o preco de hoje nao muda", ndf, exact));
        const double opt = run(option_on("O", "DI", "USDBRL", Ko, T, 1e6, true), zero, &v0), o2 = 1e6 * black(St * later, Ko, imp * std::sqrt(T - t), P("DI", t, T)),
                     wrong = 1e6 * black(St * later, Ko, hist * std::sqrt(T - t), P("DI", t, T));
        check(std::fabs(opt / o2 - 1.0) < 0.02 && std::fabs(v0[0] - v0[1]) < 1e-6 && std::fabs(wrong / o2 - 1.0) > 0.04, std::string("opcao, drift ") + (zero ? "zero" : "do diferencial") + fmt(": cambio com vol historica, premio com a implicita: %.0f x %.0f", opt, o2));
    }

    {  // o valor de hoje e sempre o do mercado dos VAs: asiaticas, strike flutuante, reset, vol por prazo e outro numero de fatores
        GenericMarket m = s.market;
        set_vol_term(m.scalars[X], {0.5, 1.0}, {0.12, 0.2, 0.16});
        m = hull_white_market(m, 1);
        GenericMarket h = s.market;
        scale(h, 0.7);
        const GenericMarket sim = simulation_market(m, real_world(m, h));
        std::vector<GenericTrade> ts;
        for (int k = 0; k < 4; ++k) {
            GenericTrade a;
            a.id = "a" + std::to_string(k);
            GenericFlow f;
            f.curve = "DI", f.scalar = "USDBRL", f.t_pay = 1.5, f.amount = 1e6;
            if (k == 3) f.t_fix = 1.25, f.t_reset = 0.75;
            else for (int d = 60; d <= 300; d += 20) f.average.push_back({d / 252.0, 1.0 / 13, {}});
            if (k == 1) f.option = true, f.strike = 5.7;
            if (k == 2) f.option = f.floating_strike = true, f.t_fix = f.t_pay;
            a.flows = {f};
            ts.push_back(a);
        }
        ts.push_back(option_on("o", "DI", "USDBRL", 5.7, 1.75, 1e6, true));
        double gap = 0.0, other = 0.0;
        GenericConfig c = sample::daily_config(400);
        c.vega = false;
        for (const auto& q : ts) {
            GenericNettingSet n;
            n.id = "N", n.trades = {q};
            const double a = GenericEngine(sim, {n}, {}, c).dump_path(0).mtm[0], b = GenericEngine(m, {n}, {}, c).dump_path(0).mtm[0], z2 = GenericEngine(h, {n}, {}, c).dump_path(0).mtm[0];
            gap = std::max(gap, std::fabs(a / b - 1.0)), other = std::max(other, std::fabs(z2 / b - 1.0));
        }
        check(gap < 1e-12 && other > 0.05, fmt("valor de hoje = o do mercado dos VAs em 5 produtos: dif. %.0e (com a historica seria %.0f%%)", gap, 100 * other));
        GenericNettingSet n;
        n.id = "N", n.trades = ts;
        check(throws([&] { GenericEngine(sim, {n}, {}, c).run(SensMode::Hybrid); }, "sem sensibilidades"), "sensibilidade no mercado do PFE e recusada");
    }
    {
        GenericMarket a = s.market, b = s.market, c = s.market;
        a.curves[0].f0[3] += 1e-6, b.scalars[X].S0 *= 1.0001, c.scalars.pop_back();
        check(throws([&] { real_world(s.market, a); }, "difere") && throws([&] { real_world(s.market, b); }, "difere") && throws([&] { real_world(s.market, c); }, "inexistente"), "recusa curva, preco ou ativo diferente entre os dois mercados");
        GenericMarket m = s.market;
        m.scalars.erase(m.scalars.begin() + 1, m.scalars.end());
        m.vol_source = "implicita", m.vol_kept = "USD NTNB";
        const std::string p = (std::filesystem::temp_directory_path() / "xva_test_pfe.txt").string();
        write_market(p, "2026-01-05", m);
        const GenericMarket r = read_market(p).market;
        std::filesystem::remove(p);
        check(r.vol_source == "implicita" && r.vol_kept == "USD NTNB", "a origem da vol vai e volta no arquivo de mercado");
    }
    {  // PFE na grade, exposição por cenário, e a interpolação contra a simulação diária, com os mesmos cenários
        GenericNettingSet n;
        n.id = "D", n.trades = {foreign_vs_cdi("S", "DI", "USDBRL", 0.05, 2.0, 2e6, 1.08e7, true)};
        GenericConfig c = sample::daily_config(4000);
        c.grid = GridKind::Monthly, c.path_exposures = true;
        const RatedSet rated{"A", n};
        const GenericResult month = set_engine(joint, joint.market, rated.rating, n, c).run();
        c.grid = GridKind::Daily;
        const GenericResult same = set_engine(joint, joint.market, rated.rating, n, c).run();
        c.pfe_grid = true;
        const GenericResult day = set_engine(joint, joint.market, rated.rating, n, c).run();
        const auto &pm = month.sets[0].pfe, &pd = day.sets[0].pfe;
        double gap = 0.0, quantile = 0.0;
        for (std::size_t m = 0; m < pm.size(); ++m) {
            gap = std::max({gap, std::fabs(pd[21 * m] / std::max(same.sets[0].pfe[m], 1.0) - 1.0) * (same.sets[0].pfe[m] > 0.0), std::fabs(day.t_pfe[21 * m] - same.t_pfe[m])});
            std::vector<float> x(month.sets[0].exposure.begin() + static_cast<std::ptrdiff_t>(m * 4000), month.sets[0].exposure.begin() + static_cast<std::ptrdiff_t>((m + 1) * 4000));
            std::sort(x.begin(), x.end());
            quantile = std::max(quantile, std::fabs(x[quantile_index(4000, 0.95)] - pm[m]));
        }
        check(pd.size() == 21 * pm.size() && gap == 0.0, "pfe_grid: um valor por dia, e nos meses o mesmo de antes");
        check(quantile == 0.0 && day.sets[0].exposure == same.sets[0].exposure && same.sets[0].exposure.size() == 4000 * pm.size(), "exposicao por cenario: nas datas mensais, e o quantil dela e o PFE");
        double root = 0.0, line = 0.0, after = 0.0, coupon = 0.0;  // pior erro contra a diária: primeiro mês, meses sem cupom, meses que acabam num cupom
        for (int d = 1; d < 21 * static_cast<int>(pm.size() - 1); ++d) {
            const int m = d / 21;
            if (d % 21 == 0) continue;
            const double a = pd[21 * m], b = pd[21 * (m + 1)], truth = pd[d];
            const double r = qf::xa::book_io::between_dates(a, b, 21 * m, 21 * (m + 1), d) / truth - 1.0, l = (a + (b - a) * (d % 21) / 21.0) / truth - 1.0;
            if (m == 0) root = std::max(root, std::fabs(r)), line = std::max(line, std::fabs(l));
            else (m % 6 == 5 ? coupon : after) = std::max(m % 6 == 5 ? coupon : after, std::fabs(r));
        }
        check(root < 0.04 && root < 0.5 * line, fmt("perfil diario interpolado, 1o mes: erro de ate %.1f%% (reta no tempo: %.1f%%)", 100 * root, 100 * line));
        check(after < 0.04, fmt("perfil diario interpolado, outros meses: erro de ate %.1f%%", 100 * after));
        check(coupon > 2.0 * after && coupon < 0.20, fmt("mes que acaba num cupom: a interpolacao nao ve o salto, e erra ate %.1f%%", 100 * coupon));
    }
    std::printf("\n%s\n", g_failures ? "HA FALHAS" : "tudo certo");
    return g_failures ? 1 : 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "erro: %s\n", e.what());
    return 1;
}
