// Barreira de cambio (barrier_formula.hpp e barrier_on; docs/conceitos/barreiras.md)
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>

#include "qf/xasset/barrier_smile.hpp"
#include "qf/xasset/explain.hpp"
#include "qf/xasset/generic_mc_sample.hpp"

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
    GenericMarket still = m;  // juros parados: a formula e exata
    for (auto& c : still.curves) for (auto& r : c.vol) std::fill(r.begin(), r.end(), 0.0);
    const char* X = "USDBRL";
    const std::size_t x = m.scalar(X);
    const double fx = m.scalars[x].S0, N = 1e6, T = 1.0, fix = T - 2 / 252.0;
    GenericConfig cfg;
    cfg.n_paths = 64, cfg.event_nodes = cfg.stable_draws = true, cfg.pfe = false, cfg.own.hazard = flat_curve(0.015);
    auto one = [](std::vector<GenericTrade> t) {
        GenericNettingSet n;
        n.id = "NS", n.trades = std::move(t), n.hazard = StepCurve{{1}, {0.03, 0.05}};
        return n;
    };
    auto path = [&](const GenericMarket& k, const GenericTrade& t, std::size_t p = 0) { return GenericEngine(k, {one({t})}, {}, cfg).dump_path(p).mtm; };
    auto bar = [&](double K, double H, bool in, bool daily, bool call, double q = 1.0, double end = 1.0) { return barrier_on("t", "DI", X, K * fx, H * fx, fx, in, daily, end - 2 / 252.0, end, q * N, call); };
    struct Kind { double K, H; bool call; };
    const Kind kinds[] = {{1.05, 1.25, true}, {1.05, 0.93, true}, {1.05, 0.93, false}, {1.05, 1.15, false}, {1.0, 1.02, true}, {1.2, 1.1, true}, {0.9, 0.95, false}, {1.1, 1.05, false}};

    {  // identidades, cenario a cenario
        double io = 0.0, far = 0.0, near = 0.0, low = 0.0, top = 0.0;
        for (bool daily : {false, true})
            for (const Kind& k : kinds)
                for (std::size_t p : {0u, 5u, 20u, 33u}) {
                    const auto a = path(m, bar(k.K, k.H, true, daily, k.call), p), b = path(m, bar(k.K, k.H, false, daily, k.call), p), e = path(m, european_on("t", "DI", X, k.K * fx, fix, T, N, k.call), p);
                    const auto f = path(m, bar(k.K, k.H > 1 ? 50 : 0.02, false, daily, k.call), p), c = path(m, bar(k.K, k.H > 1 ? 1 + 1e-9 : 1 - 1e-9, false, false, k.call), p);
                    for (std::size_t i = 0; i < e.size(); ++i) {
                        io = std::max(io, std::fabs(a[i] + b[i] - e[i])), far = std::max(far, std::fabs(f[i] - e[i]));
                        low = std::min({low, a[i], b[i]}), top = std::max({top, a[i] - e[i], b[i] - e[i]});
                    }
                    near = std::max(near, std::fabs(c[0]));
                }
        check(io < 1e-6, fmt("knock-in + knock-out = europeia, em todas as datas e cenarios (R$ %.0e)", io));
        check(far < 1e-6 && near < 1.0, fmt("barreira muito longe = europeia (R$ %.0e); encostada no cambio = zero (R$ %.0e)", far, near));
        check(low > -1e-6 && top < 1e-6, "entre zero e a europeia, sempre");
    }
    {  // contra o contrato simulado na grade diaria. Continuo: ponte browniana. Fixing diario: so o fechamento
        GenericConfig day = cfg;
        day.grid = GridKind::Daily, day.n_paths = 40000;
        const double sig = m.scalars[x].vol;
        for (int stochastic = 0; stochastic < 2; ++stochastic) {
            const GenericMarket& k = stochastic ? m : still;
            const GenericEngine e(k, {one({european_on("t", "DI", X, fx, fix, T, N, true)})}, {}, day);
            const std::size_t J = std::size(kinds);
            std::vector<double> s(2 * J), ss(2 * J), half(2 * J);
            std::vector<double> S(253);
            for (std::size_t p = 0; p < day.n_paths; ++p) {
                double B = 0.0;
                e.observe_scenario(p, [&](const GenericEngine::MarketView& v) {
                    const int d = e.nodes()[v.node];
                    if (d <= 252) S[d] = v.spot(x);
                    if (d == 252) B = v.log_b;
                });
                for (std::size_t j = 0; j < J; ++j) {
                    const double H = kinds[j].H * fx, K = kinds[j].K * fx, w = kinds[j].call ? 1.0 : -1.0, pay = N * std::max(w * (S[250] - K), 0.0) * std::exp(-B);
                    double live = 1.0;
                    bool closed = true;
                    for (int d = 1; d <= 250; ++d) {
                        const double a = (kinds[j].H > 1 ? 1 : -1) * std::log(H / S[d - 1]), b = (kinds[j].H > 1 ? 1 : -1) * std::log(H / S[d]);
                        live *= a <= 0 || b <= 0 ? 0.0 : -std::expm1(-2 * a * b * 252 / (sig * sig));
                        closed = closed && b > 0;
                    }
                    for (int q = 0; q < 2; ++q) {
                        const double y = pay * (q ? double(closed) : live);
                        if (p % 2 == 0) half[q * J + j] = y;
                        else { const double a = 0.5 * (half[q * J + j] + y); s[q * J + j] += a, ss[q * J + j] += a * a; }
                    }
                }
            }
            double worst = 0.0, off = 0.0, eur = 0.0;
            std::printf("        knock-out de 1 ano, %s. R$ mil por US$ 1 milhao: simulado | formula\n", stochastic ? "juros aleatorios" : "juros parados");
            for (int q = 0; q < 2; ++q)
                for (std::size_t j = 0; j < J; ++j) {
                    const double n = double(day.n_paths / 2), mc = s[q * J + j] / n, se = std::sqrt((ss[q * J + j] / n - mc * mc) / n), v = path(k, bar(kinds[j].K, kinds[j].H, false, q == 1, kinds[j].call))[0];
                    eur = path(k, european_on("t", "DI", X, kinds[j].K * fx, fix, T, N, kinds[j].call))[0];
                    std::printf("          %s %s K %.2f H %.2f: %8.2f (+-%.2f) | %8.2f   europeia %8.2f\n", q ? "diario  " : "continuo", kinds[j].call ? "call" : "put ", kinds[j].K, kinds[j].H, mc / 1e3, se / 1e3, v / 1e3, eur / 1e3);
                    worst = std::max(worst, std::fabs(v - mc) / std::max(se, 1.0)), off = std::max(off, std::fabs(v - mc) / eur);
                }
            if (!stochastic) check(worst < 3.5, fmt("juros parados: 16 barreiras dentro do erro da simulacao diaria (pior: %.1f erros padrao)", worst));
            else check(off < 0.01, fmt("juros aleatorios: a menos de 1%% da europeia (pior: %.2f%%; %.1f erros padrao)", 100 * off, worst));
        }
    }
    {  // grade mensal: a media dos cenarios descontados e o preco de hoje, em todas as datas
        GenericConfig big = cfg;
        big.n_paths = 40000;
        double worst = 0.0;
        for (int stochastic = 0; stochastic < 2; ++stochastic)
            for (const Kind& k : kinds)
                for (bool in : {false, true}) {
                    const auto t = bar(k.K, k.H, in, false, k.call);
                    const GenericMarket& mk = stochastic ? m : still;
                    const GenericResult r = GenericEngine(mk, {one({t})}, {}, big).run();
                    const double v0 = path(mk, t)[0], e = path(mk, european_on("t", "DI", X, k.K * fx, fix, T, N, k.call))[0];
                    for (std::size_t i = 0; i + 1 < r.t.size() && r.t[i] < fix; ++i) worst = std::max(worst, std::fabs(r.sets[0].epe[i] - v0) / e);
                }
        check(worst < 0.03, fmt("a exposicao media, descontada, e o preco de hoje em toda data (pior: %.1f%% da europeia)", 100 * worst));
    }
    {  // sensibilidades
        std::vector<GenericTrade> t;
        int n = 0;
        for (const Kind& k : kinds)
            for (int q = 0; q < 4; ++q) t.push_back(bar(k.K, k.H, q & 1, q & 2, k.call, n % 3 ? 1.0 : -0.8, 1.0 + 0.25 * (n % 4))), t.back().id += std::to_string(n++);
        for (int kind = 0; kind < 3; ++kind) {
            auto s = one(t);
            if (kind == 1) s.csa = sample::csa(sample::CsaKind::Threshold, 0.0);
            if (kind == 2) s.fx_jump = FxJump{X, 0.1};
            GenericConfig q = cfg;
            q.vega = true;
            const GenericEngine e(m, {s}, {}, q);
            const auto h = e.run(SensMode::Hybrid), f = e.run(SensMode::FullTape);
            State dir = e.zero_state();
            for (auto& c : dir.curve) for (std::size_t j = 0; j < c.size(); ++j) c[j] = 1.0 + 0.2 * double(j % 3);
            double gap = std::max({std::fabs(h.dcva.scalar[x] / f.dcva.scalar[x] - 1), std::fabs(h.dfva.scalar[x] / f.dfva.scalar[x] - 1), std::fabs(h.vcva.scalar[x] / f.vcva.scalar[x] - 1), std::fabs(dot(h.dcva, dir) / dot(f.dcva, dir) - 1)});
            double all = 0.0, dv = 0.0;
            for (std::size_t c = 0; c < h.vcva.curve.size(); ++c) for (std::size_t k = 0; k < h.vcva.curve[c].size(); ++k) for (std::size_t d = 0; d < h.vcva.curve[c][k].size(); ++d) all += std::fabs(f.vcva.curve[c][k][d]), dv += std::fabs(f.vcva.curve[c][k][d] - h.vcva.curve[c][k][d]);
            gap = std::max(gap, dv / all);
            dir.scalar[x] = fx;
            const State up = axpy(e.state(), 1e-7, dir), dn = axpy(e.state(), -1e-7, dir);
            const double bump = std::fabs((e.run(SensMode::None, &up).cva - e.run(SensMode::None, &dn).cva) / 2e-7 / dot(h.dcva, dir) - 1);
            auto vol = [&](double d) { GenericMarket b = m; b.scalars[x].vol += d; return GenericEngine(b, {s}, {}, q).run().cva; };
            const double vega = std::fabs((vol(1e-6) - vol(-1e-6)) / 2e-6 / h.vcva.scalar[x] - 1);
            check(gap < 1e-8 && bump < 1e-3 && vega < 1e-3, std::string(kind == 0 ? "sem CSA" : kind == 1 ? "com CSA" : "com salto do cambio no default") + fmt(": deltas e vegas do hibrido = fita (%.0e) = motor refeito (%.0e e, na vol, %.0e)", gap, bump, vega));
        }
    }
    {  // carteira: a probabilidade no lugar do sorteio encolhe um pouco a exposicao
        GenericConfig big = cfg;
        big.n_paths = 40000;
        const auto t = bar(1.05, 0.93, false, false, true), hedge = forward_on("f", "DI", X, 1.05 * fx, fix, T, -0.8 * N);
        const GenericEngine e(m, {one({t, hedge})}, {}, big);
        const GenericResult r = e.run();
        std::vector<double> hard(r.t.size());
        const double sig = m.scalars[x].vol;
        std::uint64_t seed = 88172645463325252ull;
        auto uniform = [&] { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return double(seed >> 11) / 9007199254740992.0; };
        const GenericEngine only(m, {one({hedge})}, {}, big), fresh(m, {one({t})}, {}, big);
        double soft_sum = 0.0, hard_sum = 0.0;
        for (std::size_t p = 0; p < 8000; ++p) {
            const auto a = fresh.dump_path(p).mtm, b = only.dump_path(p).mtm;
            double before = 0.0, live = 1.0, B[64] = {};
            int alive = 1;
            fresh.observe_scenario(p, [&](const GenericEngine::MarketView& v) {
                const std::size_t i = v.node;
                B[i] = v.log_b;
                const double S = v.spot(x), H = 0.93 * fx;
                if (i > 0 && fresh.nodes()[i] <= 250) {
                    const double d0 = std::log(before / H), d1 = std::log(S / H), dt = (fresh.nodes()[i] - fresh.nodes()[i - 1]) / 252.0;
                    const double s = d0 <= 0 || d1 <= 0 ? 0.0 : -std::expm1(-2 * d0 * d1 / (sig * sig * dt));
                    live *= s;
                    if (uniform() > s) alive = 0;
                }
                before = S;
                if (i < a.size() && fresh.nodes()[i] < 250) {
                    const double full = live > 0 ? a[i] / live : 0.0;
                    soft_sum += std::max(a[i] + b[i], 0.0) * std::exp(-B[i]), hard_sum += std::max(full * alive + b[i], 0.0) * std::exp(-B[i]);
                }
            });
        }
        std::printf("        call knock-out + NDF contrario: exposicao com a probabilidade / com o toque sorteado = %.4f\n", soft_sum / hard_sum);
        check(soft_sum <= hard_sum * 1.002 && soft_sum > 0.95 * hard_sum, "a exposicao da carteira fica no maximo 5% abaixo da do toque sorteado");
    }
    {  // vanna-volga contra um modelo com smile em que a barreira tem formula: S - c e lognormal, sem juros
        const double S = 5.0, c = 2.5, s = 0.30, T1 = 1.0;
        auto vol = [&](double K) {  // vol de Black do preco desse modelo
            const double p = barrier::black(S - c, K - c, s, 1.0);
            double a = 0.01, b = 1.0;
            for (int i = 0; i < 80; ++i) { const double q = 0.5 * (a + b); (barrier::black(S, K, q, 1.0) < p ? a : b) = q; }
            return 0.5 * (a + b);
        };
        const double atm = vol(S * std::exp(0.5 * 0.0225));
        std::printf("        smile de %.1f%% (strike -15%%) a %.1f%% (+20%%). Knock-out em %% do cambio: exato | vol do strike | vanna-volga\n", 100 * vol(0.85 * S), 100 * vol(1.2 * S));
        double strike = 0.0, vv = 0.0;
        for (const Kind& k : kinds) {
            const barrier::Terms t{S, S, T1, k.K * S, k.H * S, k.call ? 1.0 : -1.0, k.H > 1, false, 0.0};
            const double exact = barrier::alive_payoff<double>(std::log(S - c), std::log(S - c), std::log(t.H - c), s * s * T1, t.K - c, t.w, t.up);
            const auto p = barrier::smile_price(t, atm, vol);
            std::printf("          %s K %.2f H %.2f: %6.3f | %6.3f | %6.3f\n", k.call ? "call" : "put ", k.K, k.H, 100 * exact / S, 100 * p.one_vol / S, 100 * p.smile / S);
            strike += std::fabs(p.one_vol - exact), vv += std::fabs(p.smile - exact);
        }
        check(vv < 0.5 * strike, fmt("o vanna-volga erra menos da metade do que erra a vol do strike (soma: %.3f%% contra %.3f%% do cambio)", 100 * vv / S, 100 * strike / S));
        double far = 0.0, io = 0.0, none = 0.0;
        for (const Kind& k : kinds)
            for (bool up : {false, true}) {
                barrier::Terms t{S, 1.05 * S, T1, k.K * S, up ? 50 * S : 0.02 * S, k.call ? 1.0 : -1.0, up, false, 0.0};
                far = std::max(far, std::fabs(barrier::smile_price(t, atm, vol).smile - barrier::smile_price(t, atm, vol).european));
                t.H = k.H * S, t.up = k.H > 1;
                const auto o = barrier::smile_price(t, atm, vol), f = barrier::smile_price(t, atm, [&](double) { return atm; });
                t.in = true;
                const auto i = barrier::smile_price(t, atm, vol);
                io = std::max(io, std::fabs(i.smile + o.smile - o.european)), none = std::max(none, std::fabs(f.smile - f.one_vol));
            }
        check(far < 1e-6 && io < 1e-12 && none < 1e-12, "vanna-volga: barreira longe = europeia com a vol do strike; in + out = europeia; sem smile nao muda nada");
    }
    {  // o tempo passa
        GenericMarket hit = m;
        hit.scalars[x].S0 = 0.92 * fx;
        const auto out = bar(1.05, 0.93, false, false, true), in = bar(1.05, 0.93, true, false, true), e = european_on("t", "DI", X, 1.05 * fx, fix, T, N, true);
        const auto a = age(out, 1, hit, m), b = age(in, 1, hit, m), c = age(e, 1, hit, m), d = age(out, 1, m, m);
        const auto later = age(*b, 1, m, m), dead = age(*a, 1, m, m);  // o cambio volta: o toque fica
        check(a->flows[0].barrier->touched && path(hit, *a)[0] == 0.0 && std::fabs(path(hit, *b)[0] / path(hit, *c)[0] - 1) < 1e-12 && !d->flows[0].barrier->touched && path(m, *dead)[0] == 0.0 && path(m, *later)[0] > 0.0,
              "tocou: o knock-out morre, o knock-in vira europeia, e continua assim se o cambio volta");
        auto at_end = [&](bool k, double S) { GenericMarket q = m; q.scalars[x].S0 = S; auto t = barrier_on("t", "DI", X, 0.95 * fx, 0.93 * fx, fx, k, true, 1 / 252.0, 3 / 252.0, N, true); return path(q, *age(t, 1, q, m))[0]; };
        check(at_end(false, fx) > 0 && at_end(true, fx) == 0 && at_end(false, 0.9 * fx) == 0, "no fixing: o knock-out que nao tocou paga; o knock-in que nao tocou, nao");
        int bad = 0;
        for (int k = 0; k < 3; ++k) try {
            auto t = bar(1.05, 0.93, false, false, true);
            if (k == 0) t = barrier_on("t", "DI", X, fx, fx, fx, false, false, 1, 1, N, true);
            if (k == 1) t.flows[0].option = false;
            if (k == 2) t.flows[0].barrier->level = -1;
            path(m, t);
        } catch (const std::invalid_argument&) { ++bad; }
        check(bad == 3, "recusas: barreira no proprio cambio, em NDF e negativa");
    }
    std::printf("\n%s\n", g_failures ? (std::to_string(g_failures) + " FALHA(S)").c_str() : "TUDO OK");
    return g_failures != 0;
}
int main() try { return run(); } catch (const std::exception& e) {
    std::printf("[FALHOU] excecao: %s\n", e.what());
    return 1;
}
