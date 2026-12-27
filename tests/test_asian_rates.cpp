// Vol dos juros nas opcoes sobre a media, em US$ e no quanto (RateCov em gmc/engine_fixings.hpp; docs/conceitos/asiaticas.md §4)
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>

#include "qf/xasset/commodity.hpp"
#include "qf/xasset/explain_sample.hpp"

using namespace qf::xa::gmc;

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "[ OK  ]" : "[FALHOU]", what.c_str());
    if (!ok) ++g_failures;
}
static std::string fmt(const char* f, double a, double b = 0.0, double c = 0.0) {
    char s[256];
    std::snprintf(s, sizeof s, f, a, b, c);
    return s;
}
static GenericNettingSet one(std::vector<GenericTrade> t) {
    GenericNettingSet n;
    n.id = "N", n.trades = std::move(t), n.hazard = StepCurve{{1, 2}, {0.03, 0.05, 0.06}};
    return n;
}
using CP = CommodityPay;
using CF = CommodityFx;

static int run() {
    const char *FX = "USDBRL", *OIL = "BRENTBRL";
    const sample::DailyBooks w({3}, 11);
    const GenericMarket m = add_commodity(w.now().market, NewCommodity{"BRENT", "Brent", "barril", 80.0, 0.34, {{0.25, 79}, {0.5, 78}, {1, 76}, {2, 73}, {3, 71}}, {{FX, -0.30}}});
    const std::size_t X = m.scalar(FX), C = m.scalar(OIL);
    const double x0 = m.scalars[X].S0;
    GenericConfig cfg;
    cfg.n_paths = 64, cfg.event_nodes = cfg.stable_draws = true, cfg.pfe = false, cfg.own.hazard = flat_curve(0.015);
    auto pv = [&](const GenericTrade& t, bool rates = true) {
        GenericConfig k = cfg;
        k.option_rate_vol = rates;
        return GenericEngine(m, {one({t})}, {}, k).dump_path(0).mtm[0];
    };
    auto no_lag = [&](const GenericTrade& t) {
        GenericConfig k = cfg;
        k.fixing_lag = false;
        return GenericEngine(m, {one({t})}, {}, k).dump_path(0).mtm[0];
    };
    // fixings mensais: caem nos nos, entao o contrato simulado e exato
    auto monthly = [](double T, int n) {
        std::vector<AverageFixing> a;
        for (int k = n; k-- > 0;) a.push_back({T - k / 12.0, 1.0 / n, {}});
        return a;
    };
    const double T = 4.0;
    const int last = static_cast<int>(T * 252);
    using Path = std::function<double(std::size_t, int)>;  // (ativo, dia)
    struct Case {
        std::string name;
        GenericTrade t;
        std::function<double(const Path&)> pay;
        double scale;  // notional em R$
        double tol = 0.01;
    };
    std::vector<Case> cases;
    auto mean = [=](int n, auto&& f) {
        double s = 0.0;
        for (int k = 0; k < n; ++k) s += f(last - 21 * k) / n;
        return s;
    };
    const double fwd = x0 * std::exp((zero_rate(m, "DI", T) - zero_rate(m, m.scalars[X].drift.foreign, T)) * T);
    for (int n : {1, 12, 48}) {
        const double K = n == 48 ? 0.5 * (x0 + fwd) : fwd;
        cases.push_back({"dolar, media de " + std::to_string(n) + " meses", asian_option_on("t", "DI", FX, K, monthly(T, n), T, 1e6, true), [=](const Path& s) { return 1e6 * std::max(mean(n, [&](int d) { return s(X, d); }) - K, 0.0); }, 1e6 * x0});
    }
    cases.push_back({"dolar, put, media de 12 meses", asian_option_on("t", "DI", FX, fwd, monthly(T, 12), T, 1e6, false), [=](const Path& s) { return 1e6 * std::max(fwd - mean(12, [&](int d) { return s(X, d); }), 0.0); }, 1e6 * x0});
    cases.push_back({"strike flutuante, 24 meses", asian_floating_option_on("t", "DI", FX, T, monthly(T, 24), T, 1e6, true), [=](const Path& s) { return 1e6 * std::max(s(X, last) - mean(24, [&](int d) { return s(X, d); }), 0.0); }, 1e6 * x0});
    auto deal = [&](CP p, CF fx, double K, int n, bool final_ptax) {
        CommodityDeal d;
        d.pair = OIL, d.pay = p, d.fx = fx, d.K = K, d.t_fix = d.T_pay = T, d.quantity = 1e4, d.final_ptax = final_ptax, d.fixed_fx = fx == CF::Quanto ? 5.5 : 0.0;
        if (n) d.average = monthly(T, n);
        return commodity_trade("t", d);
    };
    // NDF: strike quase zero, para comparar so o termo medio
    for (int n : {3, 12, 24, 48})
        cases.push_back({"NDF, media de " + std::to_string(n) + " meses", asian_forward_on("t", "DI", FX, 1e-9, monthly(T, n), T, 1e6), [=](const Path& s) { return 1e6 * mean(n, [&](int d) { return s(X, d); }); }, 1e6 * x0, 2e-4});
    cases.push_back({"NDF, 12 meses, pago 1 ano depois", asian_forward_on("t", "DI", FX, 1e-9, monthly(T - 1, 12), T, 1e6), [=](const Path& s) { return 1e6 * mean(12, [&](int d) { return s(X, d - 252); }); }, 1e6 * x0, 2e-4});
    const double KU = 70.0, KR = 70.0 * fwd, bbl = 1e4 * 80 * x0;
    auto usd = [=](const Path& s, int d) { return s(C, d) / s(X, d); };
    cases.push_back({"commodity em R$, 12 meses", deal(CP::Call, CF::Composite, KR, 12, false), [=](const Path& s) { return 1e4 * std::max(mean(12, [&](int d) { return s(C, d); }) - KR, 0.0); }, bbl});
    cases.push_back({"commodity em R$, PTAX final", deal(CP::Call, CF::Composite, KR, 12, true), [=](const Path& s) { return 1e4 * std::max(mean(12, [&](int d) { return usd(s, d); }) * s(X, last) - KR, 0.0); }, bbl});
    cases.push_back({"strike em US$, um fixing", deal(CP::Call, CF::Dollar, KU, 0, false), [=](const Path& s) { return 1e4 * s(X, last) * std::max(usd(s, last) - KU, 0.0); }, bbl});
    cases.push_back({"strike em US$, PTAX final", deal(CP::Call, CF::Dollar, KU, 12, true), [=](const Path& s) { return 1e4 * s(X, last) * std::max(mean(12, [&](int d) { return usd(s, d); }) - KU, 0.0); }, bbl});
    cases.push_back({"strike em US$, PTAX diaria", deal(CP::Call, CF::Dollar, KU, 12, false), [=](const Path& s) { return 1e4 * std::max(mean(12, [&](int d) { return s(C, d) - KU * s(X, d); }), 0.0); }, bbl});
    cases.push_back({"quanto, 12 meses", deal(CP::Call, CF::Quanto, KU, 12, false), [=](const Path& s) { return 5.5e4 * std::max(mean(12, [&](int d) { return usd(s, d); }) - KU, 0.0); }, bbl});
    {
        GenericConfig big = cfg;
        big.n_paths = 100000;
        const GenericEngine e(m, {one({cases[2].t, cases[4].t, cases.back().t})}, {}, big);  // o cambio e a commodity, com todos os meses na grade
        // Controles: dolar e commodity do ultimo dia, descontados. A media dos dois e conhecida e exata (a de um NDF)
        GenericTrade d1, d2;
        d1.id = d2.id = "k", d1.flows = {{"DI", T, 1.0, FX, {}, {}}}, d2.flows = {{"DI", T, 1.0, OIL, {}, {}}};
        const double exact[2] = {pv(d1), pv(d2)};
        const std::size_t J = cases.size();
        std::vector<double> sy(J), syy(J), half(J);
        std::vector<std::array<double, 2>> syz(J, {0.0, 0.0});
        double sz[2] = {}, szz[3] = {}, hz[2] = {};
        std::vector<double> x(last + 1), c(last + 1);
        const Path at = [&](std::size_t a, int d) { return a == X ? x[d] : c[d]; };
        for (std::size_t p = 0; p < big.n_paths; ++p) {
            double B = 0.0;
            e.observe_scenario(p, [&](const GenericEngine::MarketView& v) {
                const int d = e.nodes()[v.node];
                x[d] = v.spot(X), c[d] = v.spot(C);
                if (d == last) B = v.log_b;
            });
            const double df = std::exp(-B), z[2] = {x[last] * df, c[last] * df};
            double za[2];
            for (int k = 0; k < 2; ++k) za[k] = 0.5 * (hz[k] + z[k]) - exact[k], hz[k] = z[k];
            if (p % 2) sz[0] += za[0], sz[1] += za[1], szz[0] += za[0] * za[0], szz[1] += za[0] * za[1], szz[2] += za[1] * za[1];
            for (std::size_t j = 0; j < J; ++j) {
                const double y = cases[j].pay(at) * df;
                if (p % 2 == 0) half[j] = y;
                else { const double a = 0.5 * (half[j] + y); sy[j] += a, syy[j] += a * a, syz[j][0] += a * za[0], syz[j][1] += a * za[1]; }
            }
        }
        double worst = -1.0, before = 0.0, lag = 0.0;
        std::printf("        opcoes de 4 anos, premio em bp do notional:  contrato simulado | formula | sem a vol dos juros\n");
        for (std::size_t j = 0; j < cases.size(); ++j) {
            const double n = double(big.n_paths / 2), my = sy[j] / n, m0 = sz[0] / n, m1 = sz[1] / n, a = szz[0] / n - m0 * m0, b = szz[1] / n - m0 * m1, d = szz[2] / n - m1 * m1, u = syz[j][0] / n - my * m0, g = syz[j][1] / n - my * m1,
                         k0 = (u * d - g * b) / (a * d - b * b), k1 = (g * a - u * b) / (a * d - b * b), mc = my - k0 * m0 - k1 * m1, se = std::sqrt(std::max(syy[j] / n - my * my - k0 * u - k1 * g, 0.0) / n), v = pv(cases[j].t), old = pv(cases[j].t, false), bp = 1e4 / cases[j].scale;
            std::printf("          %-34s %8.1f (+-%.1f) | %8.1f (%+.1f%%) | %8.1f (%+.1f%%)\n", cases[j].name.c_str(), mc * bp, se * bp, v * bp, 100 * (v / mc - 1), old * bp, 100 * (old / mc - 1));
            worst = std::max(worst, (std::fabs(v - mc) - 3 * se) / mc - cases[j].tol), before = std::max(before, std::fabs(old / mc - 1));
            if (cases[j].tol < 1e-3) std::printf("            sem o atraso do fixing: %+.1f bp do termo; com ele: %+.2f (+-%.2f)\n", 1e4 * (no_lag(cases[j].t) / mc - 1), 1e4 * (v / mc - 1), 1e4 * se / mc), lag = std::max(lag, no_lag(cases[j].t) / mc - 1);
        }
        check(worst < 0.0 && before > 0.03 && lag > 0.001, fmt("cinco NDFs a menos de 2 bp e onze opcoes de 4 anos contra o contrato simulado: a menos de 1%%. Sem a vol dos juros: ate %.1f%%", 100 * before));
    }
    {  // vega: hibrido = fita = bump direto nas vols, por curva
        std::vector<GenericTrade> t;
        for (std::size_t j = 1; j < cases.size(); ++j) t.push_back(cases[j].t), t.back().id += std::to_string(j);
        t.push_back(asian_option_on("d", "DI", FX, x0, daily_average(390 / 252.0, 30), 392 / 252.0, -8e5, true));  // dias no meio do mes
        t.push_back(asian_floating_option_on("e", "DI", FX, 420 / 252.0, daily_average(390 / 252.0, 30), 422 / 252.0, 8e5, false));
        GenericConfig k = cfg;
        k.vega = true;
        const GenericEngine e(m, {one(t)}, {}, k);
        const auto h = e.run(SensMode::Hybrid), f = e.run(SensMode::FullTape);
        double tape = 0.0, bump = 0.0;
        for (std::size_t c = 0; c < m.curves.size(); ++c) {
            double level = 0.0;  // curva sem vol nao tem fator sorteado: a vega dela nao se compara
            for (const auto& r : m.curves[c].vol) for (double v : r) level += std::fabs(v);
            if (h.vcva.curve[c].empty() || level == 0.0) continue;
            double all = 0.0, gap = 0.0, dir = 0.0;
            for (std::size_t a = 0; a < h.vcva.curve[c].size(); ++a)
                for (std::size_t d = 0; d < h.vcva.curve[c][a].size(); ++d)
                    all += std::fabs(f.vcva.curve[c][a][d]), gap += std::fabs(h.vcva.curve[c][a][d] - f.vcva.curve[c][a][d]), dir += h.vcva.curve[c][a][d];
            if (all == 0.0) continue;
            tape = std::max(tape, gap / all);
            auto cva = [&](double s) {
                GenericMarket b = m;
                for (auto& r : b.curves[c].vol) for (double& v : r) v += s;
                return GenericEngine(b, {one(t)}, {}, k).run().cva;
            };
            bump = std::max(bump, std::fabs((cva(1e-7) - cva(-1e-7)) / 2e-7 - dir) / std::max(std::fabs(dir), 1e-3 * all));
        }
        check(tape < 1e-9 && bump < 1e-4, fmt("vega de juros por curva, fator e tenor: hibrido = fita (%.0e) = motor refeito (%.0e)", tape, bump));
    }
    {  // a tabela com pesos do contrato, no lugar dos pesos vezes o forward: quanto custa
        const auto t = asian_option_on("t", "DI", FX, fwd, monthly(T, 48), T, 1e6, true);
        auto even = t;
        double all = 0.0;
        for (auto& q : even.flows[0].average) q.weight *= std::exp(0.08 * q.t), all += q.weight;
        for (auto& q : even.flows[0].average) q.weight /= all;
        const double a = pv(even), b = pv(t);
        check(a > b && std::isfinite(a), fmt("media com pesos crescentes vale mais: %.0f x %.0f", a, b));
    }
    std::printf("\n%s\n", g_failures ? (std::to_string(g_failures) + " FALHA(S)").c_str() : "TUDO OK");
    return g_failures != 0;
}
int main() try { return run(); } catch (const std::exception& e) {
    std::printf("[FALHOU] excecao: %s\n", e.what());
    return 1;
}
