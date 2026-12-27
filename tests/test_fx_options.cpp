// Europeia, collar, spread e digital de cambio (european_on, collar_on, spread_on, digital_on)
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>

#include "qf/xasset/explain.hpp"
#include "qf/xasset/generic_mc_sample.hpp"
#include "qf/xasset/hjm_calibration.hpp"
#include "qf/xasset/smile.hpp"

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

static int run() {
    sample::Size z;
    z.years = 3.0;
    const GenericMarket m = sample::market(z);
    const char* X = "USDBRL";
    const std::size_t x = m.scalar(X);
    const double fx = m.scalars[x].S0, N = 1e6;
    GenericConfig cfg;
    cfg.n_paths = 64, cfg.event_nodes = cfg.stable_draws = true, cfg.pfe = false, cfg.own.hazard = flat_curve(0.015);
    auto one = [](std::vector<GenericTrade> t) {
        GenericNettingSet n;
        n.id = "NS", n.trades = std::move(t), n.hazard = StepCurve{{1}, {0.03, 0.05}};
        return n;
    };
    auto path = [&](const GenericMarket& k, const GenericTrade& t, std::size_t p = 0) { return GenericEngine(k, {one({t})}, {}, cfg).dump_path(p).mtm; };
    auto pv = [&](const GenericMarket& k, const GenericTrade& t) { return path(k, t)[0]; };
    const double T = 2.0, fix = T - 2 / 252.0, F1 = fx * std::exp(zero_rate(m, "DI", T) * T - zero_rate(m, m.scalars[x].drift.foreign, T) * T), D = std::exp(-zero_rate(m, "DI", T) * T);

    {  // identidades, cenario a cenario
        double cp = 0.0, col = 0.0, spr = 0.0, dig = 0.0;
        const double K = 1.05 * fx, K2 = 1.25 * fx;
        for (std::size_t p : {0u, 5u, 20u}) {
            auto v = [&](const GenericTrade& t) { return path(m, t, p); };
            const auto c = v(european_on("t", "DI", X, K, fix, T, N, true)), q = v(european_on("t", "DI", X, K, fix, T, N, false)), f = v(forward_on("t", "DI", X, K, fix, T, N)),
                       c2 = v(european_on("t", "DI", X, K2, fix, T, N, true)), q2 = v(european_on("t", "DI", X, K2, fix, T, N, false)), e = v(collar_on("t", "DI", X, K, K, fix, T, N)),
                       g = v(collar_on("t", "DI", X, K, K2, fix, T, N)), cs = v(spread_on("t", "DI", X, K, K2, fix, T, N, true)), ps = v(spread_on("t", "DI", X, K, K2, fix, T, N, false)),
                       up = v(digital_on("t", "DI", X, K, fix, T, N, true)), dn = v(digital_on("t", "DI", X, K, fix, T, N, false));
            GenericTrade cash;
            cash.id = "t", cash.flows = {{"DI", T, N, "", {}, {}}};
            const auto b = v(cash);
            for (std::size_t i = 0; i < c.size(); ++i) {
                cp = std::max(cp, std::fabs(c[i] - q[i] - f[i]));
                col = std::max({col, std::fabs(e[i] - f[i]), std::fabs(g[i] - (c2[i] - q[i]))});
                spr = std::max({spr, std::fabs(cs[i] - (c[i] - c2[i])), std::fabs(ps[i] - (q2[i] - q[i]))});
                dig = std::max(dig, std::fabs(up[i] + dn[i] - b[i]));
            }
        }
        check(cp < 1e-8 * N && col < 1e-8 * N, fmt("call - put = NDF, e collar = call - put, em todas as datas e cenarios (R$ %.0e)", std::max(cp, col)));
        check(spr < 1e-8 * N, fmt("spreads = diferenca das duas opcoes (R$ %.0e)", spr));
        check(dig < 1e-7 * N, fmt("digital de alta + digital de baixa = o valor pago, descontado (R$ %.0e)", dig));
    }
    {  // a vol cotada volta: calibra-se a vol do cambio descontando os juros, e a europeia sai na cotacao
        double worst = 0.0, before = 0.0;
        GenericConfig old = cfg;
        old.option_rate_vol = false;
        for (double t : {0.5, 1.0, 2.0, 3.0}) {
            const double sd = model_spot_vol(m, x, t) * std::sqrt(t), K = 1.1 * fx, F = fx * std::exp((zero_rate(m, "DI", t) - zero_rate(m, m.scalars[x].drift.foreign, t)) * t), d1 = std::log(F / K) / sd + 0.5 * sd;
            const double exact = N * std::exp(-zero_rate(m, "DI", t) * t) * (F * aad::normal_cdf(d1) - K * aad::normal_cdf(d1 - sd));
            const auto c = option_on("t", "DI", X, K, t, N, true);
            worst = std::max(worst, std::fabs(pv(m, c) / exact - 1)), before = std::max(before, std::fabs(GenericEngine(m, {one({c})}, {}, old).dump_path(0).mtm[0] / exact - 1));
        }
        check(worst < 1e-10 && before > 0.005, fmt("europeia = Black com a vol implicita do modelo, juros incluidos (%.0e). So com a vol do cambio, errava ate %.1f%%", worst, 100 * before));
    }
    {  // digital contra N(d2), sem smile, com fixing e pagamento no mesmo dia: conta fechada
        const double sd = model_spot_vol(m, x, T) * std::sqrt(T);
        double worst = 0.0, wide = 0.0;
        std::printf("        digital / P N(d2) - 1, por strike/forward, largura de 1%% e de 5%%:");
        for (double k : {0.8, 0.9, 1.0, 1.1, 1.3}) {
            const double K = k * F1, exact = N * D * aad::normal_cdf((std::log(F1 / K) - 0.5 * sd * sd) / sd);
            const double a = pv(m, digital_on("t", "DI", X, K, T, T, N, true)) / exact - 1, b = pv(m, digital_on("t", "DI", X, K, T, T, N, true, 0.05)) / exact - 1;
            std::printf(" %.1f: %.4f%% e %.3f%%;", k, 100 * a, 100 * b);
            worst = std::max(worst, std::fabs(a)), wide = std::max(wide, std::fabs(b));
        }
        std::printf("\n");
        check(worst < 5e-4 && wide > 10 * worst, fmt("sem smile, a digital = P N(d2), e o erro cai com o quadrado da largura (%.4f%% e %.3f%%)", 100 * worst, 100 * wide));
    }
    {  // contra o contrato simulado, com o degrau de verdade
        GenericConfig big = cfg;
        big.n_paths = 40000;
        double worst = 0.0;
        std::string line;
        struct Case { GenericTrade t; std::function<double(double)> pay; };
        std::vector<Case> cs;
        for (double k : {0.95, 1.1, 1.3}) {
            const double K = k * fx, H = 1.2 * K;
            cs.push_back({european_on("t", "DI", X, K, fix, T, N, false), [=](double s) { return N * std::max(K - s, 0.0); }});
            cs.push_back({collar_on("t", "DI", X, K, H, fix, T, N), [=](double s) { return N * (std::max(s - H, 0.0) - std::max(K - s, 0.0)); }});
            cs.push_back({spread_on("t", "DI", X, K, H, fix, T, N, true), [=](double s) { return N * (std::min(std::max(s, K), H) - K); }});
            cs.push_back({digital_on("t", "DI", X, K, fix, T, N, true), [=](double s) { return s > K ? N : 0.0; }});
        }
        const GenericEngine e(m, {one({cs[0].t})}, {}, big);
        std::vector<double> s1(cs.size()), s2(cs.size()), half(cs.size());
        for (std::size_t p = 0; p < big.n_paths; ++p) {
            double S = 0.0, B = 0.0;
            e.observe_scenario(p, [&](const GenericEngine::MarketView& v) {
                const int d = e.nodes()[v.node];
                if (d == 502) S = v.spot(x);
                if (d == 504) B = v.log_b;
            });
            for (std::size_t j = 0; j < cs.size(); ++j) {
                const double y = cs[j].pay(S) * std::exp(-B);
                if (p % 2 == 0) half[j] = y;
                else { const double a = 0.5 * (half[j] + y); s1[j] += a, s2[j] += a * a; }
            }
        }
        for (std::size_t j = 0; j < cs.size(); ++j) {
            const double n = double(big.n_paths / 2), mean = s1[j] / n, se = std::sqrt((s2[j] / n - mean * mean) / n), v = pv(m, cs[j].t);
            worst = std::max(worst, std::fabs(v - mean) / se);
            if (j < 4) line += fmt("%.0f x %.0f; ", v, mean);
        }
        std::printf("        formula x contrato simulado, R$: %s\n", line.c_str());
        check(worst < 3.5, fmt("12 opcoes contra o contrato simulado, com o degrau na digital (pior: %.1f erros padrao)", worst));
    }
    {  // smile: a digital precisa da inclinacao
        SmileQuotes all = read_smiles("data/smile_ilustrativo.csv"), usd;
        for (const auto& [a, q] : all) if (a == X) usd[a] = q;
        const GenericMarket w = add_smiles(m, usd);
        const double atm = model_spot_vol(m, x, T), P = D;
        double worst = 0.0, naive = 0.0;
        for (double k : {0.95, 1.0, 1.1}) {
            const double K = k * F1;
            auto vol = [&](double q) { return atm * smile_scale(w, european_on("t", "DI", X, q, T, T, N, true).flows[0]); };
            const double sd = vol(K) * std::sqrt(T), d2 = (std::log(F1 / K) - 0.5 * sd * sd) / sd, d1 = d2 + sd, skew = (vol(K * 1.0001) - vol(K * 0.9999)) / (0.0002 * K);
            const double flat = N * P * aad::normal_cdf(d2), exact = flat - N * P * F1 * std::exp(-0.5 * d1 * d1) * 0.3989422804014327 * std::sqrt(T) * skew;
            const double v = pv(w, digital_on("t", "DI", X, K, T, T, N, true));
            std::printf("        smile, strike/forward %.2f: N(d2) %.0f, com a inclinacao %.0f, motor %.0f\n", k, flat, exact, v);
            worst = std::max(worst, std::fabs(v / exact - 1)), naive = std::max(naive, std::fabs(flat / exact - 1));
        }
        check(worst < 2e-3 && naive > 0.02, fmt("com smile, o motor pega a inclinacao (erro %.2f%%). So N(d2) erraria ate %.1f%%", 100 * worst, 100 * naive));
    }
    {  // sensibilidades
        std::vector<GenericTrade> t;
        for (double s : {1.0, -0.7}) {
            t.push_back(european_on("a", "DI", X, 1.1 * fx, 1.5, 1.5 + 2 / 252.0, s * N, s < 0));
            t.push_back(collar_on("b", "DI", X, 0.95 * fx, (1.2 + 0.05 * s) * fx, fix, T, s * N));
            t.push_back(digital_on("c", "DI", X, (1.1 + 0.05 * s) * fx, fix, T, s * N * fx, s > 0));
        }
        for (int csa = 0; csa < 2; ++csa) {
            auto n = one(t);
            if (csa) n.csa = sample::csa(sample::CsaKind::Threshold, 0.0);
            GenericConfig q = cfg;
            q.vega = true;
            const GenericEngine e(m, {n}, {}, q);
            const auto h = e.run(SensMode::Hybrid), f = e.run(SensMode::FullTape);
            State dir = e.zero_state();
            for (auto& c : dir.curve) for (std::size_t j = 0; j < c.size(); ++j) c[j] = 1.0 + 0.2 * double(j % 3);
            const double gap = std::max({std::fabs(h.dcva.scalar[x] / f.dcva.scalar[x] - 1), std::fabs(h.dfva.scalar[x] / f.dfva.scalar[x] - 1), std::fabs(h.vcva.scalar[x] / f.vcva.scalar[x] - 1), std::fabs(dot(h.dcva, dir) / dot(f.dcva, dir) - 1)});
            dir.scalar[x] = fx;
            const State up = axpy(e.state(), 1e-7, dir), dn = axpy(e.state(), -1e-7, dir);
            const double bump = std::fabs((e.run(SensMode::None, &up).cva - e.run(SensMode::None, &dn).cva) / 2e-7 / dot(h.dcva, dir) - 1);
            check(gap < 1e-9 && bump < 1e-3, std::string(csa ? "com CSA" : "sem CSA") + fmt(": deltas e vega do hibrido = fita (%.0e) = motor refeito (%.0e)", gap, bump));
        }
    }
    {  // o tempo passa: fixou e ainda nao pagou
        const auto t = digital_on("d", "DI", X, 0.5 * fx, 5 / 252.0, 7 / 252.0, N, true);
        const auto a = age(t, 6, m, m);
        check(a && a->flows[0].fixing.has_value() && std::fabs(pv(m, *a) / (N * std::exp(-zero_rate(m, "DI", 1 / 252.0) / 252)) - 1) < 1e-9 && !age(t, 7, m, m), "digital fixada dentro do dinheiro: vale o valor pago, descontado, e some no pagamento");
        bool bad = false;
        try { digital_on("d", "DI", X, fx, 1, 1, N, true, 0.0); } catch (const std::invalid_argument&) { bad = true; }
        check(bad, "recusa digital com largura zero");
    }
    std::printf("\n%s\n", g_failures ? (std::to_string(g_failures) + " FALHA(S)").c_str() : "TUDO OK");
    return g_failures != 0;
}
int main() try { return run(); } catch (const std::exception& e) {
    std::printf("[FALHOU] excecao: %s\n", e.what());
    return 1;
}
