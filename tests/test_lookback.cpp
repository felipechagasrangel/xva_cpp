// Lookback de cambio (lookback_formula.hpp e lookback_on; docs/conceitos/lookback.md)
#include <cmath>
#include <cstdio>
#include <string>

#include "qf/xasset/barrier_smile.hpp"
#include "qf/xasset/explain_sample.hpp"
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
    {  // a formula sozinha: contra a integral da probabilidade de toque, e as derivadas contra diferencas
        double worst = 0.0, slope = 0.0;
        for (double s : {1.0, -1.0})
            for (double g : {0.09, -0.04, 1e-3, 1e-4, 1e-6, 0.0, -1e-5})
                for (double sd : {0.02, 0.16, 0.4})
                    for (double b : {0.0, 0.03, 0.2}) {
                        const double S = 5.4, lnS = std::log(S), lnF = lnS + g, lnL = lnS + s * b, v = sd * sd;
                        auto f = [&](double a, double c, double l, double w) { return lookback::beyond<double>(a, c, l, w, s); };
                        const int n = 4000;
                        const double wide = 9 * sd + std::fabs(g), h = wide / n;  // em ln: dx = x d(ln x)
                        double sum = 0.0;
                        for (int k = 0; k < n; ++k) {
                            const double y = lnL + s * (k + 0.5) * h;
                            sum += (1.0 - barrier::no_touch(lnS, lnF, y, v, s > 0)) * std::exp(y) * h;
                        }
                        worst = std::max(worst, std::fabs(f(lnS, lnF, lnL, v) - sum) / (S * sd));
                        using barrier::Dual;
                        const Dual o = lookback::beyond<Dual>(Dual::input(lnS, 0), Dual::input(lnF, 1), Dual::input(lnL, 2), Dual::input(v, 3), s);
                        const double e = 1e-3 * sd, u = 1e-4 * v;
                        const double d[4] = {(f(lnS + e, lnF, lnL, v) - f(lnS - e, lnF, lnL, v)) / (2 * e), (f(lnS, lnF + e, lnL, v) - f(lnS, lnF - e, lnL, v)) / (2 * e), (f(lnS, lnF, lnL + e, v) - f(lnS, lnF, lnL - e, v)) / (2 * e), (f(lnS, lnF, lnL, v + u) - f(lnS, lnF, lnL, v - u)) / (2 * u) * sd};
                        for (int k = 0; k < 4; ++k) slope = std::max(slope, std::fabs((k == 3 ? o.d[3] * sd : o.d[k]) - d[k]) / S);
                    }
        check(worst < 1e-5 && slope < 1e-4, fmt("formula = integral da chance de toque (%.0e) e derivadas = diferencas (%.0e), tambem com juros iguais", worst, slope));
    }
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
    struct Kind { double K; bool call; double seen; };  // K em fracao do cambio; 0: strike flutuante. seen: extremo ja visto
    const Kind kinds[] = {{1.05, true, 0}, {0.95, true, 0}, {0.98, false, 0}, {0.9, false, 0}, {0, true, 0}, {0, false, 0}, {1.05, true, 1.12}, {0, true, 0.93}, {0, false, 1.08}};
    auto look = [&](const Kind& k, bool daily, double q = 1.0, double end = 1.0) { return lookback_on("t", "DI", X, k.K > 0 ? std::optional<double>(k.K * fx) : std::nullopt, daily, end - 2 / 252.0, end, q * N, k.call, k.seen * fx); };

    {  // identidades, cenario a cenario
        double low = 0.0, parity = 0.0, far = 0.0, order = 0.0;
        for (bool daily : {false, true})
            for (std::size_t p : {0u, 5u, 20u, 33u}) {
                for (const Kind& k : kinds) {
                    if (k.K == 0) continue;
                    const auto a = path(m, look(k, daily), p), e = path(m, european_on("t", "DI", X, k.K * fx, fix, T, N, k.call), p);
                    for (std::size_t i = 0; i < a.size(); ++i) low = std::min(low, a[i] - e[i]);
                }
                // max - K = (max - S_T) + (S_T - K), se K esta abaixo do cambio de hoje
                const auto a = path(m, look({0.95, true, 0}, daily), p), b = path(m, look({0, false, 0}, daily), p), f = path(m, forward_on("t", "DI", X, 0.95 * fx, fix, T, N), p);
                const auto s = path(m, look({0, false, 50}, daily), p), g = path(m, forward_on("t", "DI", X, 50 * fx, fix, T, N), p), c = path(m, look({0, false, 0}, false), p);
                for (std::size_t i = 0; i < a.size(); ++i) parity = std::max(parity, std::fabs(a[i] - b[i] - f[i])), far = std::max(far, std::fabs(s[i] + g[i]) / 50), order = std::max(order, daily && i == 0 ? b[i] - c[i] : 0.0);
            }
        check(low > -1.0, fmt("maior ou igual a europeia de mesmo strike, em todas as datas e cenarios (folga de R$ %.0e)", -low));
        check(parity < 1e-6 && far < 1e-6, fmt("strike fixo = strike flutuante + NDF (R$ %.0e); extremo ja muito longe = NDF (R$ %.0e)", parity, far));
        check(order <= 0.0, "so o fixing de cada dia: vale menos que a continua");
    }
    {  // contra o contrato simulado na grade diaria
        GenericConfig day = cfg;
        day.grid = GridKind::Daily, day.n_paths = 40000;
        const double sig = m.scalars[x].vol;
        const std::size_t J = std::size(kinds);
        for (int stochastic = 0; stochastic < 2; ++stochastic) {
            const GenericMarket& k = stochastic ? m : still;
            const GenericEngine e(k, {one({european_on("t", "DI", X, fx, fix, T, N, true)})}, {}, day);
            std::vector<double> s(2 * J), ss(2 * J), half(2 * J), S(253);
            std::uint64_t seed = 88172645463325252ull;
            auto uniform = [&] { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return (double(seed >> 11) + 0.5) / 9007199254740992.0; };
            for (std::size_t p = 0; p < day.n_paths; ++p) {
                double B = 0.0;
                e.observe_scenario(p, [&](const GenericEngine::MarketView& v) {
                    const int d = e.nodes()[v.node];
                    if (d <= 252) S[d] = v.spot(x);
                    if (d == 252) B = v.log_b;
                });
                double hi[2] = {std::log(fx), std::log(fx)}, lo[2] = {hi[0], hi[0]};  // [continua, diaria]
                for (int d = 1; d <= 250; ++d) {
                    const double a = std::log(S[d - 1]), b = std::log(S[d]), q = -2 * sig * sig / 252;
                    hi[1] = std::max(hi[1], b), lo[1] = std::min(lo[1], b);
                    hi[0] = std::max(hi[0], 0.5 * (a + b + std::sqrt((a - b) * (a - b) + q * std::log(uniform()))));
                    lo[0] = std::min(lo[0], 0.5 * (a + b - std::sqrt((a - b) * (a - b) + q * std::log(uniform()))));
                }
                for (int q = 0; q < 2; ++q)
                    for (std::size_t j = 0; j < J; ++j) {
                        const Kind& c = kinds[j];
                        const double M = std::max(std::exp(hi[q]), c.seen * fx), L = c.seen > 0 ? std::min(std::exp(lo[q]), c.seen * fx) : std::exp(lo[q]);
                        const double y = N * std::exp(-B) * std::max(c.K > 0 ? (c.call ? M - c.K * fx : c.K * fx - L) : (c.call ? S[250] - L : M - S[250]), 0.0);
                        if (p % 2 == 0) half[q * J + j] = y;
                        else { const double a = 0.5 * (half[q * J + j] + y); s[q * J + j] += a, ss[q * J + j] += a * a; }
                    }
            }
            double worst = 0.0, off = 0.0;
            std::printf("        1 ano, %s. R$ mil por US$ 1 milhao: simulado | formula\n", stochastic ? "juros aleatorios" : "juros parados");
            for (int q = 0; q < 2; ++q)
                for (std::size_t j = 0; j < J; ++j) {
                    const double n = double(day.n_paths / 2), mc = s[q * J + j] / n, se = std::sqrt((ss[q * J + j] / n - mc * mc) / n), v = path(k, look(kinds[j], q == 1))[0];
                    std::printf("          %s %s K %.2f visto %.2f: %8.2f (+-%.2f) | %8.2f\n", q ? "diaria  " : "continua", kinds[j].call ? "call" : "put ", kinds[j].K, kinds[j].seen, mc / 1e3, se / 1e3, v / 1e3);
                    worst = std::max(worst, std::fabs(v - mc) / se), off = std::max(off, std::fabs(v / mc - 1));
                }
            if (!stochastic) check(worst < 3.5, fmt("juros parados: 18 casos dentro do erro da simulacao diaria (pior: %.1f erros padrao)", worst));
            else check(off < 0.015, fmt("juros aleatorios: a menos de 1,5%% do simulado (pior: %.2f%%; %.1f erros padrao)", 100 * off, worst));
        }
    }
    {  // grade mensal: a media dos cenarios descontados e o preco de hoje, em todas as datas
        GenericConfig big = cfg;
        big.n_paths = 40000;
        for (int stochastic = 0; stochastic < 2; ++stochastic) {
            double worst = 0.0;
            for (const Kind& k : kinds)
                for (bool daily : {false, true}) {
                    const auto t = look(k, daily);
                    const GenericMarket& mk = stochastic ? m : still;
                    const GenericResult r = GenericEngine(mk, {one({t})}, {}, big).run();
                    const double v0 = path(mk, t)[0];
                    for (std::size_t i = 0; i + 1 < r.t.size(); ++i) worst = std::max(worst, std::fabs(r.sets[0].epe[i] / v0 - 1));
                }
            check(worst < 0.02, fmt(stochastic ? "juros aleatorios: exposicao media = preco de hoje (pior: %.1f%%)" : "juros parados: a exposicao media, descontada, e o preco de hoje em toda data (pior: %.1f%%)", 100 * worst));
        }
    }
    {  // sensibilidades
        std::vector<GenericTrade> t;
        int n = 0;
        for (const Kind& k : kinds)
            for (bool daily : {false, true}) t.push_back(look(k, daily, n % 3 ? 1.0 : -0.8, 1.0 + 0.25 * (n % 4))), t.back().id += std::to_string(n++);
        for (int kind = 0; kind < 4; ++kind) {
            auto s = one(t);
            if (kind == 1) s.csa = sample::csa(sample::CsaKind::Threshold, 0.0);
            if (kind >= 2) s.fx_jump = FxJump{X, kind == 2 ? 0.1 : -0.1};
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
            const char* name[] = {"sem CSA", "com CSA", "cambio +10% no default", "cambio -10% no default"};
            check(gap < 1e-8 && bump < 1e-3 && vega < 1e-3, std::string(name[kind]) + fmt(": deltas e vegas do hibrido = fita (%.0e) = motor refeito (%.0e e, na vol, %.0e)", gap, bump, vega));
        }
    }
    {  // escada de toques contra um modelo com smile em que a lookback tem formula: S - c e lognormal, sem juros
        const double S = 5.0, c = 2.5, s = 0.30;
        auto vol = [&](double K) {
            const double p = barrier::black(S - c, K - c, s, 1.0);
            double a = 0.01, b = 1.0;
            for (int i = 0; i < 80; ++i) { const double q = 0.5 * (a + b); (barrier::black(S, K, q, 1.0) < p ? a : b) = q; }
            return 0.5 * (a + b);
        };
        const double atm = vol(S * std::exp(0.5 * 0.0225)), a = std::log(S - c);
        double strike = 0.0, vv = 0.0, none = 0.0;
        std::printf("        com smile, 1 ano, em %% do cambio: exato | uma vol | escada\n");
        for (const Kind& k : kinds) {
            if (k.seen > 0) continue;
            const bool fl = k.K == 0;
            const double w = k.call != fl ? 1.0 : -1.0, L = fl ? S : w * std::max(w * S, w * k.K * S);
            const double exact = w * (L - (fl ? S : k.K * S)) + lookback::beyond<double>(a, a, std::log(L - c), s * s, w);
            const auto p = barrier::lookback_smile_price(S, S, 1.0, k.K * S, k.call, 0.0, atm, vol), f = barrier::lookback_smile_price(S, S, 1.0, k.K * S, k.call, 0.0, atm, [&](double) { return atm; });
            std::printf("          %s K %.2f: %6.3f | %6.3f | %6.3f\n", k.call ? "call" : "put ", k.K, 100 * exact / S, 100 * p.one_vol / S, 100 * p.smile / S);
            strike += std::fabs(p.one_vol - exact), vv += std::fabs(p.smile - exact), none = std::max(none, std::fabs(f.smile - f.one_vol));
        }
        check(vv < 0.5 * strike && none < 1e-12, fmt("a escada de toques erra menos da metade de uma vol so (soma: %.3f%% contra %.3f%% do cambio); sem smile nao muda nada", 100 * vv / S, 100 * strike / S));
    }
    {  // a escada contra vol local com inclinacao e curvatura: 1 ano, simulada; o smile sai da propria simulacao
        const double S = 5.0, g = 0.04, F = S * std::exp(g);
        const int n = 100, P = 30000;
        std::vector<double> last, hi, lo;
        std::vector<double> eps(n);
        std::uint64_t seed = 88172645463325252ull;
        auto uniform = [&] { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return (double(seed >> 11) + 0.5) / 9007199254740992.0; };
        for (int p = 0; p < P; ++p) {
            for (int i = 0; i < n; i += 2) { const double r = std::sqrt(-2 * std::log(uniform())), a = 6.283185307179586 * uniform(); eps[i] = r * std::cos(a), eps[i + 1] = r * std::sin(a); }
            for (double w : {1.0, -1.0}) {
                double at = 0, up = 0, dn = 0;
                for (int i = 0; i < n; ++i) {
                    const double k = std::clamp(at, -0.5, 0.5), v = 0.155 * std::clamp(1 + 1.2 * k + 3 * k * k, 0.4, 3.0), y = at + (g - 0.5 * v * v) / n + v * 0.1 * eps[i] * w, d = (at - y) * (at - y), q = -2 * v * v / n;
                    up = std::max(up, 0.5 * (at + y + std::sqrt(d + q * std::log(uniform())))), dn = std::min(dn, 0.5 * (at + y - std::sqrt(d + q * std::log(uniform())))), at = y;
                }
                last.push_back(S * std::exp(at)), hi.push_back(S * std::exp(up)), lo.push_back(S * std::exp(dn));
            }
        }
        std::vector<double> v;
        for (int j = 0; j <= 45; ++j) {
            const double k = -0.4 + 0.02 * j, K = F * std::exp(k);
            double c = 0.0, a = 0.01, b = 1.0;
            for (double s : last) c += (k < 0 ? std::max(K - s, 0.0) : std::max(s - K, 0.0)) / last.size();
            if (k < 0) c += F - K;
            for (int i = 0; i < 60; ++i) { const double q = 0.5 * (a + b); (barrier::black(F, K, q, 1.0) < c ? a : b) = q; }
            v.push_back(0.5 * (a + b));
        }
        auto vol = [&](double K) { const double u = (std::clamp(std::log(K / F), -0.38, 0.47) + 0.4) / 0.02; const int j = std::min(int(u), 44); return v[j] + (u - j) * (v[j + 1] - v[j]); };
        const double atm = vol(F * 1.012);
        double single = 0.0, ladder = 0.0;
        for (const Kind& k : {Kind{1.05, true, 0}, {1.2, true, 0}, {0.95, false, 0}, {0.85, false, 0}, {0, true, 0}, {0, false, 0}}) {
            double mc = 0.0;
            for (std::size_t p = 0; p < last.size(); ++p) mc += (k.K > 0 ? std::max(k.call ? hi[p] - k.K * S : k.K * S - lo[p], 0.0) : k.call ? last[p] - lo[p] : hi[p] - last[p]) / last.size();
            const auto o = barrier::lookback_smile_price(S, F, 1.0, k.K * S, k.call, 0.0, atm, vol);
            single += std::fabs(o.one_vol - mc), ladder += std::fabs(o.smile - mc);
        }
        check(ladder < 0.5 * single, fmt("contra vol local com inclinacao e curvatura, idem (soma: %.2f%% contra %.2f%% do cambio)", 100 * ladder / S, 100 * single / S));
    }
    {  // o tempo passa
        const Kind fl{0, false, 0};
        GenericMarket hit = m, back = m;
        hit.scalars[x].S0 = 1.1 * fx;
        const auto a = age(look(fl, false), 1, hit, m), b = age(*a, 1, back, hit);
        check(a->flows[0].lookback->extreme == 1.1 * fx && b->flows[0].lookback->extreme == 1.1 * fx && path(m, *b)[0] > path(m, look(fl, false))[0], "o maximo do dia fica guardado quando o cambio volta");
        auto t = lookback_on("t", "DI", X, {}, true, 1 / 252.0, 3 / 252.0, N, false);
        GenericMarket down = m;
        down.scalars[x].S0 = 0.98 * fx;
        const auto end = age(t, 1, down, m);
        const double due = N * 0.02 * fx;
        check(std::fabs(path(down, *end)[0] / due - 1) < 2e-3, "no fixing: a put flutuante deve maximo - cambio final");
        int bad = 0;
        for (int k = 0; k < 4; ++k) try {
            auto q = look(kinds[0], false);
            if (k == 0) q.flows[0].option = false;
            if (k == 1) q.flows[0].barrier = Barrier{7.0, true};
            if (k == 2) q.flows[0].lookback->extreme = -1;
            if (k == 3) q.flows[0].lookback.reset(), q.flows[0].floating_strike = true;
            path(m, q);
        } catch (const std::invalid_argument&) { ++bad; }
        check(bad == 4, "recusas: em NDF, com barreira, extremo negativo e strike flutuante sem media nem lookback");
    }
    {  // explain de um dia, com o maximo mudando
        sample::DailyBooks w({1}, 3);
        const Snapshot a = w.now(), b = w.next(false);
        const std::size_t y = a.market.scalar(X);
        const double S = a.market.scalars[y].S0, S1 = b.market.scalars[y].S0;
        RatedSet s = a.books[0].sets[0];
        s.set.csa.reset();
        s.set.trades = {lookback_on("A", "DI", X, {}, false, 126 / 252.0, 128 / 252.0, N, S1 < S), lookback_on("B", "DI", X, S, true, 250 / 252.0, 1.0, N, S1 > S)};
        Snapshot p = a, c = b;
        p.books[0].sets = {s};
        RatedSet u = s;
        for (auto& t : u.set.trades) t = *age(t, 1, b.market, a.market);
        c.books[0].sets = {u};
        const GenericConfig q = sample::daily_config(500);
        const SetRun p0 = official_run(p, s, q), c0 = official_run(c, u, q);
        const SetExplain e = explain_set(p, &s, &p0, c, &u, &c0, market_moves(p, c), q);
        Va4 sum = e.previous;
        double other = 0.0, moved = 0.0, left = 0.0;
        for (const auto& r : e.rows) {
            add(sum, r.actual);
            if (r.effect == Effect::Other) other = std::fabs(total(r.actual));
            if (r.effect == Effect::Delta || r.effect == Effect::Vol) moved += std::fabs(total(r.actual)), left += std::fabs(total(r.actual) - total(r.predicted) - total(r.convexity));
        }
        check(u.set.trades[0].flows[0].lookback->extreme == S1 && std::fabs(total(sum) - total(e.current)) < 1e-8 && other < 1e-8, fmt("explain fecha sem residuo quando o extremo muda (sobra %.1f%% do efeito de mercado fora de delta e convexidade)", 100 * left / moved));
    }
    std::printf("\n%s\n", g_failures ? (std::to_string(g_failures) + " FALHA(S)").c_str() : "TUDO OK");
    return g_failures != 0;
}
int main() try { return run(); } catch (const std::exception& e) {
    std::printf("[FALHOU] excecao: %s\n", e.what());
    return 1;
}
