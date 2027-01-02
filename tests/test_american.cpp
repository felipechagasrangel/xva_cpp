// Americana de cambio (american_formula.hpp e american_on; docs/conceitos/americana.md)
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>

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
static double black(double F, double K, double P, double v, double w) {
    const double sd = std::sqrt(v), d = std::log(F / K) / sd + 0.5 * sd;
    return w * P * (F * aad::normal_cdf(w * d) - K * aad::normal_cdf(w * (d - sd)));
}

// Diferencas finitas em ln S com exercicio em todo passo (Brennan-Schwartz). S = 1. A call sai pela simetria put-call
static double finite_differences(double K, double r, double q, double sigma, double T, bool call) {
    if (call) return K * finite_differences(1.0 / K, q, r, sigma, T, false);
    const int n = 1200, steps = 800;
    const double L = std::max(6 * sigma * std::sqrt(T), 1.0), h = 2 * L / n, dt = T / steps;
    std::vector<double> x(n + 1), g(n + 1), v, d(n + 1), y(n + 1);
    for (int i = 0; i <= n; ++i) x[i] = std::exp(-L + i * h), g[i] = std::max(K - x[i], 0.0);
    v = g;
    const double a = 0.5 * sigma * sigma / (h * h), m = (r - q - 0.5 * sigma * sigma) / (2 * h);
    for (int t = 0; t < steps; ++t) {
        const double th = t < 4 ? 1.0 : 0.5, lo = -(a - m) * dt * th, up = -(a + m) * dt * th, mid = 1 + (2 * a + r) * dt * th;
        for (int i = n - 1; i > 0; --i) {
            const double rhs = v[i] + (1 - th) * dt * ((a - m) * v[i - 1] - (2 * a + r) * v[i] + (a + m) * v[i + 1]), f = i == n - 1 ? 0.0 : up / d[i + 1];
            y[i] = rhs, d[i] = mid - f * lo;  // guarda o lado direito; elimina depois de ter o v velho inteiro
        }
        for (int i = n - 2; i > 0; --i) y[i] -= up / d[i + 1] * y[i + 1];
        v[0] = g[0], v[n] = 0.0;
        for (int i = 1; i < n; ++i) v[i] = std::max((y[i] - lo * v[i - 1]) / d[i], g[i]);
    }
    return v[n / 2];
}

// O contrato exercido na grade diaria, por tres regras: regressao (Longstaff-Schwartz, treinada em outros cenarios), a
// fronteira fixa do motor e nunca. A europeia, que tem preco exato, tira o ruido comum
struct Judge {
    double formula = 0.0, european = 0.0, regression = 0.0, error = 0.0, rule = 0.0;
    double epe_engine = 0.0, epe_contract = 0.0, epe_error = 0.0;  // exposicao descontada na metade do prazo
};
static Judge judge(const GenericMarket& m, int years, double k, bool call, std::size_t paths, int step) {
    const std::size_t x = m.scalar("USDBRL"), dom = m.curve("DI"), usd = m.curve("USD");
    const double S0 = m.scalars[x].S0, K = k * S0, w = call ? 1.0 : -1.0, s2 = m.scalars[x].vol * m.scalars[x].vol;
    const int D = 252 * years, n = D / step, half = 126 * years / step;  // o passo divide a metade do prazo
    GenericConfig c;
    c.n_paths = paths, c.stable_draws = true, c.pfe = false, c.grid = GridKind::Daily, c.n_threads = 1;
    auto book = [&](const GenericTrade& t) { GenericNettingSet s; s.id = "N", s.hazard = flat_curve(0.03), s.trades = {t}; return std::vector<GenericNettingSet>{s}; };
    const auto trade = american_on("a", "DI", "USDBRL", K, years, years, 1.0, call);
    const GenericEngine e(m, book(trade), {}, c);
    Judge o;
    o.formula = e.dump_path(0).mtm[0];
    o.european = GenericEngine(m, book(european_on("e", "DI", "USDBRL", K, years, years, 1.0, call)), {}, c).dump_path(0).mtm[0];
    const auto edge = e.exercise_boundaries().at(0);
    std::vector<float> S(paths * (n + 1)), B(S.size()), P(S.size()), Q(S.size());
    std::vector<double> level(n + 1);
    std::vector<char> alive(paths);  // ainda nao exercida na metade do prazo, olhando todo dia
    bool open = true;
    for (std::size_t p = 0; p < paths; ++p)
        e.observe_scenario(p, [&](const GenericEngine::MarketView& v) {
            const int d = e.nodes()[v.node];
            if (d == 0) open = true;
            if (d > 0 && d < 126 * years && open && w * (v.spot(x) - edge[std::min(v.node, edge.size() - 1)]) >= 0.0) open = false;
            if (d == 126 * years) alive[p] = open;
            if (d > D || d % step) return;
            const std::size_t a = p * (n + 1) + d / step;
            S[a] = float(v.spot(x)), B[a] = float(v.log_b), P[a] = float(v.bond(dom, D)), Q[a] = float(v.bond(usd, D));
            level[d / step] = edge[std::min(v.node, edge.size() - 1)];
        });
    auto at = [&](std::size_t p, int j) { return p * (n + 1) + j; };
    auto pay = [&](std::size_t p, int j) { return std::max(w * (S[at(p, j)] - K), 0.0) * std::exp(-double(B[at(p, j)])); };
    constexpr int R = 11;
    using Row = std::array<double, R>;
    auto basis = [&](std::size_t p, int j) {
        const std::size_t a = at(p, j);
        const double s = S[a] / K - 1, E = black(S[a] * Q[a] / P[a], K, P[a], s2 * (n - j) * step / 252.0, w) / K, r = -std::log(P[a]), g = -std::log(Q[a]);
        return Row{1, s, s * s, s * s * s, E, E * s, r, r * s, g, g * s, r * r};
    };
    const std::size_t H = paths / 2;
    std::vector<Row> beta(n + 1);
    std::vector<char> known(n + 1);
    std::vector<double> y(H);
    for (std::size_t p = 0; p < H; ++p) y[p] = pay(p, n);
    auto go = [&](std::size_t p, int j) {
        const Row b = basis(p, j);
        double f = 0.0;
        for (int i = 0; i < R; ++i) f += b[i] * beta[j][i];
        return pay(p, j) * std::exp(double(B[at(p, j)])) / K > f;
    };
    for (int j = n - 1; j > 0; --j) {
        double A[R][R]{}, r[R]{};
        int used = 0;
        for (std::size_t p = 0; p < H; ++p) {
            if (pay(p, j) <= 0.0) continue;
            const Row b = basis(p, j);
            const double t = y[p] * std::exp(double(B[at(p, j)])) / K;
            for (int i = 0; i < R; ++i) { r[i] += b[i] * t; for (int l = 0; l < R; ++l) A[i][l] += b[i] * b[l]; }
            ++used;
        }
        if (used < 200) continue;
        for (int i = 0; i < R; ++i) A[i][i] = A[i][i] * (1 + 1e-9) + 1e-12;
        for (int i = 0; i < R; ++i)
            for (int l = i + 1; l < R; ++l) {
                const double f = A[l][i] / A[i][i];
                for (int q = i; q < R; ++q) A[l][q] -= f * A[i][q];
                r[l] -= f * r[i];
            }
        for (int i = R - 1; i >= 0; --i) {
            for (int l = i + 1; l < R; ++l) r[i] -= A[i][l] * r[l];
            r[i] /= A[i][i], beta[j][i] = r[i];
        }
        known[j] = 1;
        for (std::size_t p = 0; p < H; ++p) if (pay(p, j) > 0.0 && go(p, j)) y[p] = pay(p, j);
    }
    double a = 0.0, b = 0.0, eu = 0.0, sq = 0.0, ex = 0.0, ex2 = 0.0;
    for (std::size_t p = H; p < paths; ++p) {
        const double end = pay(p, n);
        double v = end, u = end;
        bool dv = false, du = false;
        for (int j = 1; j < n; ++j) {
            if (j == half) {  // o que ainda nao foi exercido, pelo preco da formula naquele cenario
                const std::size_t q = at(p, j);
                const double vs = s2 * (n - j) * step / 252.0;
                const double left = !alive[p] ? 0.0 : std::exp(-double(B[q])) * american::value<double>(std::log(S[q]), std::log(S[q] * Q[q] / P[q]), std::log(P[q]), vs, vs, K, w);
                ex += left, ex2 += left * left;
            }
            if (pay(p, j) <= 0.0) continue;
            if (!dv && known[j] && go(p, j)) dv = true, v = pay(p, j);
            if (!du && w * (S[at(p, j)] - level[j]) >= 0.0) du = true, u = pay(p, j);
        }
        a += v, b += u, eu += end, sq += (v - end) * (v - end);
    }
    const double N = double(paths - H), gain = (a - eu) / N;
    o.regression = o.european + gain, o.rule = o.european + (b - eu) / N, o.error = std::sqrt((sq / N - gain * gain) / N);
    GenericConfig month = c;
    month.grid = GridKind::Monthly, month.n_paths = 20000, month.event_nodes = true;
    const GenericResult r = GenericEngine(m, book(trade), {}, month).run();
    std::size_t i = 0;
    while (i + 1 < r.t.size() && r.t[i] < 0.5 * years - 1e-9) ++i;
    o.epe_engine = r.sets[0].epe[i], o.epe_contract = ex / N, o.epe_error = std::sqrt((ex2 / N - o.epe_contract * o.epe_contract) / N);
    return o;
}

static int run() {
    {  // a formula contra diferencas finitas, e as derivadas contra diferencas
        double atm = 0.0, far = 0.0, slope = 0.0, order = 0.0;
        for (bool call : {false, true})
            for (const auto& [r, q] : {std::pair{0.1365, 0.05}, {0.10, 0.05}, {0.05, 0.05}, {0.05, 0.10}})
                for (double s : {0.12, 0.25})
                    for (double T : {0.25, 1.0, 3.0, 5.0})
                        for (double K : {0.9, 1.0, 1.1}) {
                            const double w = call ? 1.0 : -1.0, v = s * s * T, g = (r - q) * T;
                            auto f = [&](const std::array<double, 5>& z) { return american::value<double>(z[0], z[1], z[2], z[3], z[4], K, w); };
                            const std::array<double, 5> z{0.0, g, -r * T, v, 1.2 * v};
                            const double fd = finite_differences(K, r, q, s, T, call), y = f({0.0, g, -r * T, v, v});
                            (K == 1.0 ? atm : far) = std::max(K == 1.0 ? atm : far, std::fabs(y - fd));
                            order = std::max(order, std::max({black(std::exp(g), K, std::exp(-r * T), v, w), w * (1.0 - K)}) - y);
                            using D = barrier::DualN<5>;
                            const D o = american::value<D>(D::input(z[0], 0), D::input(z[1], 1), D::input(z[2], 2), D::input(z[3], 3), D::input(z[4], 4), K, w);
                            if (w * (0.0 - american::boundary(g, std::exp(-r * T), v, K, w) + std::log(1.0)) > -1e-3) continue;  // na fronteira, a segunda derivada salta
                            for (int k = 0; k < 5; ++k) {
                                auto a = z, b = z;
                                const double e = k >= 3 ? 1e-5 * v : 1e-6;
                                a[k] += e, b[k] -= e;
                                slope = std::max(slope, std::fabs((o.d[k] - (f(a) - f(b)) / (2 * e)) * (k >= 3 ? s * std::sqrt(T) : 1.0)));
                            }
                        }
        check(atm < 0.0045 && far < 0.0055, fmt("formula = diferencas finitas: erro de ate %.2f%% do notional no dinheiro e %.2f%% a 10%% dele", 100 * atm, 100 * far));
        check(order < 1e-4, fmt("vale pelo menos a europeia e o exercicio imediato (folga de %.0e do notional)", std::max(order, 0.0)));
        check(slope < 1e-4, fmt("as 5 derivadas = diferencas (%.0e)", slope));
    }
    sample::Size z;
    z.years = 5.0;
    const GenericMarket m = sample::market(z);
    GenericMarket still = m, high = m;  // juros parados; juro do dolar acima do real
    for (auto& c : still.curves) for (auto& r : c.vol) std::fill(r.begin(), r.end(), 0.0);
    for (double& f : high.curves[0].f0) f -= 0.07;
    for (double& f : high.curves[1].f0) f += 0.08;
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
    auto amer = [&](double k, bool call, double T, double q = 1.0) { return american_on("t", "DI", X, k * fx, T - 2 / 252.0, T, q * N, call); };
    auto euro = [&](double k, bool call, double T) { return european_on("t", "DI", X, k * fx, T - 2 / 252.0, T, N, call); };
    {  // contra a regressao
        struct Case { const GenericMarket* m; const char* name; int years; double k; bool call; };
        const Case cases[] = {{&still, "juros parados   ", 1, 1.0, false}, {&m, "juros aleatorios", 1, 1.0, false}, {&m, "juros aleatorios", 1, 1.1, false}, {&m, "juros aleatorios", 3, 1.0, false},
                              {&m, "juros aleatorios", 5, 1.0, false}, {&m, "juros aleatorios", 5, 1.1, false}, {&high, "dolar rende mais", 3, 1.0, true}, {&m, "juros aleatorios", 3, 1.0, true}};
        const std::size_t J = std::size(cases);
        std::vector<Judge> o(J);
        std::atomic<std::size_t> next{0};
        std::vector<std::thread> pool;
        std::vector<std::string> bad(J);
        for (int k = 0; k < 4; ++k)
            pool.emplace_back([&] {
                for (std::size_t j; (j = next++) < J;) try { o[j] = judge(*cases[j].m, cases[j].years, cases[j].k, cases[j].call, cases[j].years > 1 ? 20000 : 30000, cases[j].years == 1 ? 1 : 2 * cases[j].years - 3); } catch (const std::exception& e) { bad[j] = e.what(); }
            });
        for (auto& t : pool) t.join();
        for (const auto& b : bad) if (!b.empty()) throw std::runtime_error(b);
        double price = 0.0, rule = 0.0, expo = 0.0;
        std::printf("        R$ mil por US$ 1 milhao: europeia | formula | regressao | fronteira fixa. Exposicao no meio do prazo: motor | contrato\n");
        for (std::size_t j = 0; j < J; ++j) {
            const Judge& q = o[j];
            std::printf("          %s %d ano(s) %s K %.2f: %7.1f | %7.1f | %7.1f (+-%.1f) | %7.1f    %7.1f | %7.1f (+-%.1f)\n", cases[j].name, cases[j].years, cases[j].call ? "call" : "put ", cases[j].k, 1e3 * q.european, 1e3 * q.formula, 1e3 * q.regression, 1e3 * q.error, 1e3 * q.rule, 1e3 * q.epe_engine, 1e3 * q.epe_contract, 1e3 * q.epe_error);
            price = std::max(price, std::fabs(q.formula - q.regression) - 2.5 * q.error), rule = std::max(rule, q.regression - q.rule - 2.5 * q.error);
            expo = std::max(expo, std::fabs(q.epe_engine - q.epe_contract) - 3.5 * q.epe_error);
        }
        check(price < 0.003 * fx, fmt("formula = regressao de Longstaff-Schwartz, fora o ruido, a menos de 0,3%% do notional (pior: %.2f%%)", 100 * price / fx));
        check(rule < 0.001 * fx, fmt("a fronteira de hoje, fixa em todos os cenarios, perde no maximo %.2f%% do notional para a regressao", 100 * std::max(rule, 0.0) / fx));
        check(expo < 0.004 * fx, fmt("exposicao: exercida nao conta mais. Motor mensal = contrato dia a dia (pior, fora o ruido: %.2f%% do notional)", 100 * std::max(expo, 0.0) / fx));
    }
    {  // identidades, cenario a cenario
        auto path = [&](const GenericMarket& k, const GenericTrade& t, std::size_t p) { return GenericEngine(k, {one({t})}, {}, cfg).dump_path(p).mtm; };
        GenericMarket none = m;  // dolar sem juro: a call nunca se antecipa
        for (double& f : none.curves[1].f0) f = -0.02;
        for (auto& r : none.curves[1].vol) std::fill(r.begin(), r.end(), 0.0);
        double same = 0.0, below = 0.0, back = 0.0;
        int gone = 0;
        for (std::size_t p = 0; p < 64; ++p) {
            const auto a = path(none, amer(1.0, true, 2), p), b = path(none, euro(1.0, true, 2), p);
            for (std::size_t i = 0; i < a.size(); ++i) same = std::max(same, std::fabs(a[i] - b[i]));
            const auto u = path(m, amer(1.05, false, 2), p), v = path(m, euro(1.05, false, 2), p);
            bool dead = false;
            for (std::size_t i = 0; i + 1 < u.size(); ++i) {
                if (i == 0) below = std::max(below, v[i] - u[i]);
                if (dead) back = std::max(back, std::fabs(u[i]));
                dead = dead || (i > 0 && u[i] == 0.0);
            }
            gone += dead;
        }
        check(same < 1e-6, fmt("juro do dolar negativo: a call americana e a europeia, em todo cenario e data (R$ %.0e)", same));
        check(below <= 0.0 && back == 0.0 && gone > 5, fmt("a put vale mais que a europeia, e depois de exercida (%.0f de 64 cenarios) nao volta", gone));
        const auto deep = path(m, amer(1.6, false, 2), 3);
        check(std::fabs(deep[0] / (0.6 * fx * N) - 1) < 2e-3 && deep[2] == 0.0, "put muito dentro do dinheiro: vale o exercicio hoje, e nao ha exposicao depois");
    }
    {  // sensibilidades
        std::vector<GenericTrade> t;
        int n = 0;
        for (double k : {0.93, 0.98, 1.04})
            for (bool call : {false, true}) t.push_back(amer(k, call, 1.0 + 0.5 * (n % 4), n % 3 ? 1.0 : -0.8)), t.back().id += std::to_string(n++);
        for (int kind = 0; kind < 4; ++kind) {
            auto s = one(t);
            if (kind == 1) s.csa = sample::csa(sample::CsaKind::Threshold, 0.0);
            if (kind >= 2) s.fx_jump = FxJump{X, kind == 2 ? 0.1 : -0.1};
            GenericConfig q = cfg;
            q.vega = true;
            const GenericEngine e(high, {s}, {}, q);
            const auto h = e.run(SensMode::Hybrid), f = e.run(SensMode::FullTape);
            State dir = e.zero_state();
            for (auto& c : dir.curve) for (std::size_t j = 0; j < c.size(); ++j) c[j] = 1.0 + 0.2 * double(j % 3);
            double gap = std::max({std::fabs(h.dcva.scalar[x] / f.dcva.scalar[x] - 1), std::fabs(h.dfva.scalar[x] / f.dfva.scalar[x] - 1), std::fabs(h.vcva.scalar[x] / f.vcva.scalar[x] - 1), std::fabs(dot(h.dcva, dir) / dot(f.dcva, dir) - 1)});
            double all = 0.0, dv = 0.0;
            for (std::size_t c = 0; c < h.vcva.curve.size(); ++c) for (std::size_t k = 0; k < h.vcva.curve[c].size(); ++k) for (std::size_t d = 0; d < h.vcva.curve[c][k].size(); ++d) all += std::fabs(f.vcva.curve[c][k][d]), dv += std::fabs(f.vcva.curve[c][k][d] - h.vcva.curve[c][k][d]);
            gap = std::max(gap, dv / all);
            dir.scalar[x] = fx;
            const double bumped = std::fabs(bump(e, dir, 1e-7).dcva / dot(h.dcva, dir) - 1);
            VolState vd = GenericEngine::vols_of(high);
            for (auto& c : vd.curve) for (auto& r : c) std::fill(r.begin(), r.end(), 0.0);
            for (auto& v : vd.scalar) v = 0.0;
            for (auto& v : vd.sigma) std::fill(v.begin(), v.end(), 0.0);
            vd.scalar[x] = 1.0;
            const double vega = std::fabs(bump_vol(e, vd, 1e-6).dcva / h.vcva.scalar[x] - 1);
            const char* name[] = {"sem CSA", "com CSA", "cambio +10% no default", "cambio -10% no default"};
            check(gap < 1e-8 && bumped < 2e-3 && vega < 2e-3, std::string(name[kind]) + fmt(": deltas e vegas do hibrido = fita (%.0e) = motor refeito, com a fronteira nova (%.0e e, na vol, %.0e)", gap, bumped, vega));
        }
    }
    {  // a fronteira anda com o mercado, e o adjunto a carrega
        double worst = 0.0;
        GenericConfig q = cfg;
        q.n_paths = 20000, q.vega = true;
        for (bool call : {false, true}) {
            const GenericMarket& k = call ? high : m;
            const auto s = one({amer(1.0, call, 3)});
            const auto h = GenericEngine(k, {s}, {}, q).run(SensMode::Hybrid);
            auto cva = [&](double dr, double dv) { GenericMarket b = k; for (double& f : b.curves[0].f0) f += dr; b.scalars[x].vol += dv; return GenericEngine(b, {s}, {}, q).run().cva; };
            double delta = 0.0;
            for (double d : h.dcva.curve[0]) delta += d;
            const double r = (cva(1e-5, 0) - cva(-1e-5, 0)) / 2e-5, v = (cva(0, 1e-5) - cva(0, -1e-5)) / 2e-5;
            std::printf("        %s de 3 anos, CVA R$ %.0f. +1 bp no DI: adjunto %+.3f, bump %+.3f. +1 ponto de vol: %+.1f, %+.1f\n", call ? "call" : "put", h.cva, delta * 1e-4, r * 1e-4, h.vcva.scalar[x] * 0.01, v * 0.01);
            worst = std::max({worst, std::fabs(delta / r - 1), std::fabs(h.vcva.scalar[x] / v - 1)});
        }
        check(worst < 1e-3, fmt("delta de juros e vega com 20 mil cenarios = mercado mexido e tudo refeito (%.0e)", worst));
    }
    {  // recusas
        auto refused = [&](GenericTrade t) { try { GenericEngine(m, {one({t})}, {}, cfg); return false; } catch (const std::invalid_argument&) { return true; } };
        auto a = amer(1, true, 1), b = a, c = a, d = a;
        a.flows[0].option = false, b.flows[0].barrier = Barrier{6.5, true}, c.flows[0].lookback = Lookback{}, d.flows[0].scalar = "EQ1";
        check(refused(a) && refused(b) && refused(c) && refused(d), "recusas: em NDF, com barreira, com lookback e em ativo sem juro dos dois lados");
    }
    {  // o tempo passa e o explain fecha
        sample::DailyBooks w({1}, 3);
        const Snapshot a = w.now(), b = w.next(false);
        RatedSet s = a.books[0].sets[0];
        s.set.csa.reset();
        const double S = a.market.scalars[a.market.scalar(X)].S0;
        s.set.trades = {american_on("A", "DI", X, S, 250 / 252.0, 1.0, N, false), american_on("B", "DI", X, 1.02 * S, 502 / 252.0, 504 / 252.0, N, true)};
        Snapshot p = a, c = b;
        p.books[0].sets = {s};
        RatedSet u = s;
        for (auto& t : u.set.trades) t = *age(t, 1, b.market, a.market);
        c.books[0].sets = {u};
        const GenericConfig q = sample::daily_config(500);
        const SetRun p0 = official_run(p, s, q), c0 = official_run(c, u, q);
        const SetExplain e = explain_set(p, &s, &p0, c, &u, &c0, market_moves(p, c), q);
        Vas sum = e.previous;
        double other = 0.0, moved = 0.0, left = 0.0;
        for (const auto& r : e.rows) {
            add(sum, r.actual);
            if (r.effect == Effect::Other) other = std::fabs(total(r.actual));
            if (r.effect == Effect::Delta || r.effect == Effect::Vol) moved += std::fabs(total(r.actual)), left += std::fabs(total(r.actual) - total(r.predicted) - total(r.convexity));
        }
        check(std::fabs(total(sum) - total(e.current)) < 1e-8 && other < 1e-8, fmt("explain fecha sem residuo (sobra %.1f%% do efeito de mercado fora de delta e convexidade)", 100 * left / moved));
    }
    std::printf("\n%s\n", g_failures ? (std::to_string(g_failures) + " FALHA(S)").c_str() : "TUDO OK");
    return g_failures != 0;
}
int main() try { return run(); } catch (const std::exception& e) {
    std::printf("[FALHOU] excecao: %s\n", e.what());
    return 1;
}
