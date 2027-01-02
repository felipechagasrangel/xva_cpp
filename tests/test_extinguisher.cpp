// Extinguisher (GenericTrade::extinguisher): preço, XVA contra defaults sorteados, colateral, sensibilidades e explain.
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "qf/xasset/explain.hpp"
#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/generic_mc_sample.hpp"
#include "qf/xasset/views.hpp"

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
static constexpr double kDay = 1.0 / kDaysPerYear;
static const std::string kFx = "USDBRL";
static const StepCurve kClient{{1, 2}, {0.03, 0.05, 0.06}}, kThird{{1.5}, {0.04, 0.07}};

static GenericMarket market() {
    sample::Size z;
    z.years = 3.0;
    return sample::market(z);
}
static GenericConfig config(std::size_t paths) {
    GenericConfig c;
    c.n_paths = paths;
    c.stable_draws = c.event_nodes = true;
    c.own.hazard = flat_curve(0.01);
    return c;
}
static GenericNettingSet one(std::vector<GenericTrade> t) {
    GenericNettingSet n;
    n.id = "N", n.trades = std::move(t), n.hazard = kClient;
    return n;
}
static Extinguisher own(double recovery = 0.0) {
    Extinguisher x;
    x.recovery = recovery;
    return x;
}
static Extinguisher third(double joint, double recovery = 0.0, StepCurve h = kThird) {
    Extinguisher x;
    x.name = "R", x.joint = joint, x.recovery = recovery, x.hazard = std::move(h);
    return x;
}
static GenericTrade with(GenericTrade t, Extinguisher x) {
    t.extinguisher = std::move(x);
    return t;
}
static qf::xa::Csa csa() {
    qf::xa::Csa c;
    c.mta_cpty = c.mta_own = 1e5;
    return c;
}
static double v0(const GenericMarket& m, const GenericTrade& t) { return GenericEngine(m, {one({t})}, {}, config(2)).dump_path(0).mtm[0]; }
static double gap(const GenericResult& a, const GenericResult& b) {
    return std::max({std::fabs(a.cva - b.cva), std::fabs(a.dva - b.dva), std::fabs(a.fva - b.fva), std::fabs(a.colva - b.colva)}) / (a.cva + a.dva + 1.0);
}
template <class F>
static bool throws(F&& f, const char* word) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        return std::string(e.what()).find(word) != std::string::npos;
    }
    return false;
}

static int run() {
    const GenericMarket m = market();
    const std::size_t X = m.scalar(kFx);
    const double fx = m.scalars[X].S0, N = 1e7;
    const GenericTrade swap = foreign_vs_cdi("S", "DI", kFx, 0.05, 2.5, N / fx, N, true), other = forward_on("F", "DI", kFx, fx * 1.05, 2.0, 2.0, -1.2 * N / fx),
                       opt = option_on("O", "DI", "EQ1", m.scalars[m.scalar("EQ1")].S0, 1.5, 5e4, true);

    {  // V = soma dos fluxos, cada um vezes a sobrevivência da referência até o pagamento
        double e = 0.0;
        for (const double rec : {0.0, 0.4})
            for (const auto& t : {swap, other, opt}) {
                double v = 0.0;
                for (const auto& f : cash_flows(m, {t})) v += f.pv * std::exp(-(1.0 - rec) * kThird.integral(f.days * kDay));
                e = std::max(e, std::fabs(v0(m, with(t, third(0.3, rec))) - v) / N);
            }
        double pv = 0.0;
        const auto t = with(swap, own());
        const auto like = one({t});
        for (const auto& f : cash_flows(m, {t}, &like)) pv += f.pv;
        check(e < 1e-12 && std::fabs(pv - v0(m, t)) < 1e-6, fmt("V = fluxos x sobrevivencia da referencia (%.0e do notional); a agenda soma o MtM", e));
    }
    for (const bool margin : {false, true}) {  // hazard zero: trade comum. Hazard enorme: o trade nao existe
        auto set = [&](std::vector<GenericTrade> t) {
            auto s = one(std::move(t));
            if (margin) s.csa = csa();
            return s;
        };
        auto value = [&](GenericNettingSet s) { return GenericEngine(m, {std::move(s)}, {}, config(400)).run(); };
        const double a = gap(value(set({swap, other})), value(set({with(swap, third(0.5, 0.0, flat_curve(0.0))), other})));
        const double b = gap(value(set({other})), value(set({with(swap, third(0.0, 0.0, flat_curve(60.0))), other})));
        const double c = gap(value(set({swap, other})), value(set({with(swap, own(1.0)), other})));
        check(a < 1e-10 && b < 1e-9 && (margin || c < 1e-10), std::string(margin ? "com" : "sem") + " CSA: " +
              fmt("referencia que nunca quebra = trade comum (%.0e); que quebra logo = sem o trade (%.0e)", a, b));
    }
    {  // martingal: descontado, vezes a chance de estar vivo, o valor esperado nao anda
        const GenericResult r = GenericEngine(m, {one({with(swap, third(0.0))})}, {}, [&] { auto c = config(20000); c.pfe = false; return c; }()).run();
        const double v = v0(m, with(swap, third(0.0)));
        double e = 0.0;
        for (std::size_t k = 0; r.t[k] < 0.49; ++k) e = std::max(e, std::fabs(r.funding[0].epe[k] - r.funding[0].ene[k] - v) / N);
        check(e < 2e-3, fmt("valor esperado com a chance de extincao nao anda antes do 1o fluxo (%.3f%% do notional)", 100 * e));
    }
    // XVA contra Marshall-Olkin sorteado: tres relogios (so o cliente, so a referencia, os dois juntos)
    for (const bool margin : {false, true})
        for (const Extinguisher& x : {third(0.4, 0.25), own(0.0)}) {
            auto s = one({with(swap, x), other});
            auto rest = one({other});
            if (margin) s.csa = rest.csa = csa();
            const std::size_t paths = 1500;
            GenericConfig cfg = config(paths);
            const GenericEngine e(m, {s}, {}, cfg), eo(m, {rest}, {}, cfg);
            const GenericResult r = e.run();
            const StepCurve hr = x.own() ? kClient : kThird;
            const auto& w = r.t;
            const std::size_t E = w.size() - 1;
            std::vector<double> c(E), i(E), j(E);  // hazard de cada relogio no periodo
            for (std::size_t k = 0; k < E; ++k) {
                const double dt = w[k + 1] - w[k];
                for (int q = 0; q < 200; ++q) {
                    const double u = w[k] + (q + 0.5) * dt / 200, a = kClient.at(u), b = hr.at(u), both = x.own() ? a : std::min(x.joint * a, b);
                    c[k] += (a - both) * dt / 200, i[k] += (b - both) * dt / 200, j[k] += both * dt / 200;
                }
            }
            std::mt19937_64 rng(5);
            std::exponential_distribution<double> E1;
            double sum = 0.0, sq = 0.0;
            for (std::size_t p = 0; p < paths; ++p) {
                const PathDump d = e.dump_path(p), o = eo.dump_path(p);
                const std::size_t G = d.margin.size() / E, Go = o.margin.size() / o.mtm.size();
                std::vector<double> alive(E), joint(E), gone(E);
                for (std::size_t k = 0; k < E; ++k) {
                    const double t = w[k], own_alive = std::exp(-0.01 * t);
                    std::size_t node = 0;
                    while (d.t_node[node] < t - 1e-9) ++node;
                    const double D = std::exp(-d.log_b[node]) * own_alive * s.lgd, VO = k < o.mtm.size() ? o.mtm[k] : 0.0;
                    const double C = margin ? d.margin[k * G].after : 0.0, CO = margin && k < o.mtm.size() ? o.margin[k * Go].after : 0.0;
                    alive[k] = D * std::max(d.mtm[k] - C, 0.0);
                    joint[k] = D * std::max(VO + x.recovery * (d.mtm[k] - VO) - C, 0.0);
                    gone[k] = D * std::max(VO - CO, 0.0);
                }
                double mean = 0.0;
                const int draws = 400;
                for (int q = 0; q < draws; ++q) {
                    double tc = E1(rng), ti = E1(rng), tj = E1(rng);
                    bool ref = true;
                    for (std::size_t k = 0; k < E; ++k) {
                        const bool hc = (tc -= c[k]) < 0.0, hj = (tj -= j[k]) < 0.0;
                        if (hc || hj) {  // o cliente quebrou neste periodo; quem chega primeiro, na proporcao das hazards
                            const bool both = hj && (!hc || std::generate_canonical<double, 53>(rng) < j[k] / (c[k] + j[k]));
                            mean += !ref ? gone[k] : both ? joint[k] : alive[k];
                            break;
                        }
                        if ((ti -= i[k]) < 0.0) ref = false;
                    }
                }
                mean /= draws;
                sum += mean, sq += mean * mean;
            }
            // comparado cenario a cenario seria exato; aqui sobra so o sorteio dos defaults
            const double mc = sum / paths, se = std::sqrt((sq / paths - mc * mc) / paths);
            check(std::fabs(mc - r.cva) < 3.5 * se, std::string(margin ? "com" : "sem") + " CSA, referencia " + (x.own() ? "= cliente" : "= terceiro") + ": " +
                  fmt("CVA %.0f x %.0f com defaults sorteados (e.p. %.0f)", r.cva, mc, se));
        }
    {  // o proprio cliente: sem colateral nao ha o que perder; com colateral entregue, ha
        auto a = one({with(swap, own())}), b = a, plain = one({swap});
        b.csa = plain.csa = csa();
        const GenericResult ra = GenericEngine(m, {a}, {}, config(1000)).run(), rb = GenericEngine(m, {b}, {}, config(1000)).run(), rp = GenericEngine(m, {plain}, {}, config(1000)).run();
        check(ra.cva == 0.0 && ra.fva != 0.0 && rb.cva > rp.cva, fmt("referencia = cliente: CVA %.0f sem CSA; com CSA %.0f (swap comum: %.0f), pelo colateral entregue", ra.cva, rb.cva, rp.cva));
    }
    for (const bool margin : {false, true}) {  // hibrido = fita = bump
        auto s = one({with(swap, third(0.4, 0.25)), with(opt, own()), other});
        if (margin) s.csa = csa(), s.csa->mta_cpty = s.csa->mta_own = 0.0;
        GenericConfig cfg = config(64);
        cfg.vega = true;
        const GenericEngine e(m, {s}, {}, cfg);
        const GenericResult h = e.run(SensMode::Hybrid), t = e.run(SensMode::FullTape);
        double d = 0.0, v = 0.0, size = 0.0, vs = 0.0;
        const State* gh[] = {&h.dcva, &h.ddva, &h.dfva, &h.dcolva};
        const State* gt[] = {&t.dcva, &t.ddva, &t.dfva, &t.dcolva};
        const VolState* wh[] = {&h.vcva, &h.vdva, &h.vfva, &h.vcolva};
        const VolState* wt[] = {&t.vcva, &t.vdva, &t.vfva, &t.vcolva};
        for (int q = 0; q < 4; ++q) {
            for (std::size_t c = 0; c < m.curves.size(); ++c) {
                for (std::size_t j = 0; j < gh[q]->curve[c].size(); ++j) d = std::max(d, std::fabs(gh[q]->curve[c][j] - gt[q]->curve[c][j])), size = std::max(size, std::fabs(gt[q]->curve[c][j]));
                for (std::size_t k = 0; k < wh[q]->curve[c].size(); ++k)
                    for (std::size_t j = 0; j < wh[q]->curve[c][k].size(); ++j) v = std::max(v, std::fabs(wh[q]->curve[c][k][j] - wt[q]->curve[c][k][j])), vs = std::max(vs, std::fabs(wt[q]->curve[c][k][j]));
            }
            d = std::max(d, std::fabs(gh[q]->scalar[X] - gt[q]->scalar[X]));
        }
        State up = e.state(), dn = up;
        const double eps = 1e-5 * fx;
        up.scalar[X] += eps, dn.scalar[X] -= eps;
        const Vas a = vas(e.run(SensMode::None, &up)), b = vas(e.run(SensMode::None, &dn));
        double w = 0.0;
        for (std::size_t q = 0; q < 4; ++q) w = std::max(w, std::fabs((a[q] - b[q]) / (2 * eps) - gh[q]->scalar[X]) / (1.0 + std::fabs(h.dcva.scalar[X])));
        check(d < 1e-11 * size && v < 1e-11 * vs && w < 1e-5, std::string(margin ? "com" : "sem") + " CSA: " + fmt("delta hibrido = fita (%.0e), vega (%.0e), = bump (%.0e)", d / size, v / vs, w));
    }
    // ---- salto do dolar no default ----
    const FxJump up{kFx, 0.4};
    auto jumpy = [&](double joint, double recovery = 0.0) { auto x = third(joint, recovery); x.fx_jump = up; return x; };
    {  // V = fluxos x sobrevivencia, com o cambio a termo de quem ainda nao saltou; opcao: outro strike
        const double Tf = 1.5, T = 2.0, a = std::exp(-0.4 * kThird.integral(Tf)), q = std::exp(-kThird.integral(T)), K = fx * 1.1;
        const double f = std::fabs(v0(m, with(forward_on("F", "DI", kFx, K, Tf, T, N), jumpy(0.2))) - q * (a * v0(m, forward_on("X", "DI", kFx, 1e-9, Tf, T, N)) - v0(m, forward_on("Y", "DI", kFx, 1e-9, Tf, T, N)) + v0(m, forward_on("Z", "DI", kFx, K, Tf, T, N))));
        auto o0 = option_on("O", "DI", kFx, K, T, N, true), o1 = option_on("O", "DI", kFx, K / std::exp(-0.4 * kThird.integral(T)), T, N, true);
        const double o = std::fabs(v0(m, with(o0, jumpy(0.0))) - q * std::exp(-0.4 * kThird.integral(T)) * v0(m, o1));
        // o mesmo trade sem extinguisher nao muda de preco hoje: o salto ja esta no forward de mercado
        auto s = one({swap, o0});
        const double before = GenericEngine(m, {s}, {}, config(2)).dump_path(0).mtm[0];
        s.fx_jump = up;
        const double after = GenericEngine(m, {s}, {}, config(2)).dump_path(0).mtm[0];
        check(f < 1e-7 * N && o < 1e-7 * N && before == after, fmt("salto: preco do NDF e da opcao extinguiveis (%.0e do notional); trade comum nao muda de preco", std::max(f, o) / N));
    }
    // CVA contra defaults E saltos sorteados, com o instante verdadeiro de cada salto
    for (int kind = 0; kind < 4; ++kind) {
        const bool margin = kind % 2, client = kind >= 2;
        const double qf = 1.3 * N / fx, qo = -0.6 * N / fx, K = fx, Tx = 2.5, To = 2.0, rho = 0.3;
        // netting set: um NDF extinguivel e outro comum. client: o salto e o do proprio cliente, e nada se extingue
        auto s = client ? one({forward_on("E", "DI", kFx, K, Tx, Tx, qf), forward_on("F", "DI", kFx, K, To, To, qo)})
                        : one({with(forward_on("E", "DI", kFx, K, Tx, Tx, qf), jumpy(0.5, rho)), forward_on("F", "DI", kFx, K, To, To, qo)});
        if (client) s.fx_jump = up;
        if (margin) s.csa = csa(), s.csa->mpor_days = 0, s.csa->mta_cpty = s.csa->mta_own = 0.0;
        // pecas: valor da ponta em dolar e da ponta em reais de cada NDF, por cenario
        auto unit = [&](double k, double T, const char* id) { auto n = one({forward_on("p", "DI", kFx, k, T, T, 1.0)}); n.id = id; return n; };
        const std::size_t paths = 1500;
        const GenericEngine e(m, {s}, {}, config(paths)), pe(m, {unit(1e-9, Tx, "a"), unit(1.0, Tx, "b"), unit(1e-9, To, "c"), unit(1.0, To, "d")}, {}, config(paths));
        const GenericResult r = e.run();
        const StepCurve hr = client ? kClient : kThird;
        const std::size_t E = r.t.size() - 1;
        std::mt19937_64 rng(9);
        std::exponential_distribution<double> E1;
        auto hit = [](const std::function<double(double)>& H, double x, double end) {  // H(u) = x
            if (H(end) < x) return 1e9;
            double a = 0.0, b = end;
            for (int k = 0; k < 40; ++k) (H(0.5 * (a + b)) < x ? a : b) = 0.5 * (a + b);
            return 0.5 * (a + b);
        };
        const StepCurve both_ = [&] {
            StepCurve c{{1, 1.5, 2}, {}};
            for (double u : {0.5, 1.2, 1.7, 2.3}) c.values.push_back(client ? kClient.at(u) : std::min(0.5 * kClient.at(u), hr.at(u)));
            return c;
        }();
        auto Hc = [&](double u) { return kClient.integral(u) - both_.integral(u); };
        auto Hi = [&](double u) { return hr.integral(u) - both_.integral(u); };
        auto Hj = [&](double u) { return both_.integral(u); };
        double sum = 0.0, sq = 0.0, naive = 0.0;
        const int draws = 120;
        for (std::size_t p = 0; p < paths; ++p) {
            const PathDump d = pe.dump_path(p);
            double mean = 0.0;
            for (int q = 0; q < draws; ++q) {
                const double tc = client ? 1e9 : hit(Hc, E1(rng), r.t.back()), ti = client ? 1e9 : hit(Hi, E1(rng), r.t.back()), tj = hit(Hj, E1(rng), r.t.back());
                const double tau = std::min(tc, tj);
                if (tau > r.t.back()) continue;
                std::size_t k = 0;
                while (k + 1 < E && r.t[k + 1] <= tau) ++k;
                const double t = r.t[k];
                const bool gone = ti < t, joint = tj < tc;
                const double u = gone ? ti : t, A = std::exp(-0.4 * hr.integral(u)), before = A * (gone ? 1.4 : 1.0), now = before * (joint && !gone ? 1.4 : 1.0);
                auto value = [&](double phi, bool all) {
                    const double *v = &d.mtm[k * 4];
                    const double usd = v[0], unit_brl = v[0] - v[1], fu = v[2], fb = v[2] - v[3];  // S P_f  e  P_d
                    const double other = qo * (phi * fu - K * fb);
                    if (client) return other + qf * (phi * usd - K * unit_brl);
                    if (!all) return other;
                    const double S = std::exp(-(1.0 - rho) * (hr.integral(Tx) - hr.integral(t)));
                    return other + S * qf * (std::exp(-0.4 * hr.integral(Tx)) * usd - K * unit_brl);
                };
                const double C = margin ? value(before, !gone) : 0.0;
                double V;
                if (client || gone) V = value(now, false);
                else if (!joint) V = value(now, true);
                else V = value(now, false) + rho * (value(A, true) - value(A, false));
                std::size_t node = 0;
                while (d.t_node[node] < t - 1e-9) ++node;
                mean += s.lgd * std::exp(-d.log_b[node] - 0.01 * t) * std::max(V - C, 0.0) / draws;
            }
            sum += mean, sq += mean * mean;
        }
        const double mc = sum / paths, se = std::sqrt((sq / paths - mc * mc) / paths);
        auto plain = s;
        plain.fx_jump = {};
        for (auto& t : plain.trades)
            if (t.extinguisher) t.extinguisher->fx_jump = {};
        naive = GenericEngine(m, {plain}, {}, config(paths)).run().cva;
        check(std::fabs(mc - r.cva) < 3.5 * se, std::string(margin ? "com" : "sem") + " CSA, salto de 40% com " + (client ? "o cliente" : "o terceiro") + ": " +
              fmt("CVA %.0f x %.0f sorteado (e.p. %.0f)", r.cva, mc, se) + fmt("; sem o salto, %.0f", naive));
    }
    for (const bool margin : {false, true}) {  // adjunto com o salto, em todos os tipos de fluxo em dolar
        auto s = one({with(swap, jumpy(0.4, 0.25)), sofr_vs_cdi("L", "USD", kFx, "1D", 0.01, 2.0, N / fx, N, true), option_on("P", "DI", kFx, fx, 1.5, N / fx, false),
                      asian_option_on("Q", "DI", kFx, fx, daily_average(1.0, 40), 1.0, N / fx, true), with(asian_floating_option_on("R", "DI", kFx, 1.0, daily_average(1.0, 40), 1.0, N / fx, true), own())});
        s.fx_jump = {kFx, 0.2};
        if (margin) s.csa = csa(), s.csa->mta_cpty = s.csa->mta_own = 0.0;
        auto cfg = config(64);
        cfg.vega = true;
        const GenericEngine e(m, {s}, {}, cfg);
        const GenericResult h = e.run(SensMode::Hybrid), t = e.run(SensMode::FullTape);
        double d = 0.0, v = 0.0, w = 0.0;
        const State *gh[] = {&h.dcva, &h.ddva, &h.dfva, &h.dcolva}, *gt[] = {&t.dcva, &t.ddva, &t.dfva, &t.dcolva};
        const VolState *wh[] = {&h.vcva, &h.vdva, &h.vfva}, *wt[] = {&t.vcva, &t.vdva, &t.vfva};
        State hi = e.state(), lo = hi;
        hi.scalar[X] *= 1 + 1e-6, lo.scalar[X] *= 1 - 1e-6;
        const Vas a = vas(e.run(SensMode::None, &hi)), b = vas(e.run(SensMode::None, &lo));
        for (int q = 0; q < 4; ++q) {
            const double g = gt[q]->scalar[X];
            d = std::max(d, std::fabs(gh[q]->scalar[X] - g) / (1.0 + std::fabs(g)));
            w = std::max(w, std::fabs((a[q] - b[q]) / (2e-6 * fx) - g) / (1.0 + std::fabs(g)));
            for (std::size_t c = 0; c < m.curves.size(); ++c)
                for (std::size_t j = 0; j < gt[q]->curve[c].size(); ++j) d = std::max(d, std::fabs(gh[q]->curve[c][j] - gt[q]->curve[c][j]) / (1e3 + std::fabs(gt[q]->curve[c][j])));
            if (q < 3) v = std::max(v, std::fabs(wh[q]->scalar[X] - wt[q]->scalar[X]) / (1.0 + std::fabs(wt[q]->scalar[X])));
        }
        check(d < 1e-10 && v < 1e-10 && w < 1e-5, std::string(margin ? "com" : "sem") + " CSA, com salto: " + fmt("delta hibrido = fita (%.0e), vega (%.0e), = bump (%.0e)", d, v, w));
    }
    {  // explain: o credito da referencia tambem se move
        sample::DailyBooks w({1}, 3);
        Snapshot a = w.now();
        Snapshot b = w.next(false);
        auto& s = a.books[0].sets[0];
        const double S = a.market.scalars[a.market.scalar(kFx)].S0;
        Extinguisher x = third(0.3);
        x.rating = s.rating == "BB" ? "BBB" : "BB", x.hazard = {{}, {}};
        for (auto& [r, h] : b.hazard)
            for (double& v : h.values) v *= 1.04;
        s.set.csa.reset();
        x.fx_jump = up, s.set.fx_jump = {kFx, 0.2};
        s.set.trades = {with(forward_on("A", "DI", kFx, S, 2.0, 2.0, N / S), x), with(forward_on("B", "DI", kFx, S, 1.0, 1.0, 2 * N / S), own()), forward_on("C", "DI", kFx, S, 1.5, 1.5, N / S)};
        RatedSet c = s;
        for (auto& t : c.set.trades) t = *age(t, 1, b.market, a.market);
        const GenericConfig cfg = sample::daily_config(400);
        const SetRun p0 = official_run(a, s, cfg), c0 = official_run(b, c, cfg);
        const SetExplain e = explain_set(a, &s, &p0, b, &c, &c0, market_moves(a, b), cfg);
        Snapshot k = a;  // o pd parte do theta: a carteira de ontem em D, com a curva rolada
        k.hazard = b.hazard, k.own = b.own, k.market = roll_market(a.market, b.day - a.day);
        RatedSet q = s;
        q.set.trades.clear();
        for (const auto& t : s.set.trades) q.set.trades.push_back(*age(t, b.day - a.day, k.market, a.market));
        const Vas pd_run = official_run(k, q, cfg).v;
        check(std::fabs(total(e.files.pd) - total(pd_run)) < 1e-8 && std::fabs(total(e.files.explain_pd())) > 0.0, "arquivo pd com extinguisher = rodada cheia com o credito de hoje");
        Vas sum = e.previous;
        double other_ = 0.0, pd = 0.0, pred = 0.0;
        for (const auto& r : e.rows) {
            add(sum, r.actual);
            if (r.effect == Effect::Other) other_ = std::fabs(total(r.actual));
            if (r.effect == Effect::Pd) pd = total(r.actual), pred = total(r.predicted);
        }
        bool ref = false;
        for (const auto& r : sensitivity_rows(p0.engine, p0.r)) ref = ref || (r.kind == "credit" && r.factor == "ref " + x.rating);
        check(ref && std::fabs(total(sum) - total(e.current)) < 1e-8 && other_ < 1e-8 && pd != 0.0 && std::fabs(pd - pred) < 0.05 * std::fabs(pd),
              fmt("explain fecha; credito do cliente e da referencia: %.1f realizado, %.1f previsto", pd, pred));
    }
    {
        auto bad = [&](Extinguisher x, FundingScope f = FundingScope::NettingSet) {
            return [&, x, f] { auto c = config(2); c.funding = f; GenericEngine(m, {one({with(swap, x)})}, {}, c); };
        };
        auto jump = [&](FxJump j, FundingScope f = FundingScope::NettingSet) { return [&, j, f] { auto s = one({swap}); s.fx_jump = j; auto c = config(2); c.funding = f; GenericEngine(m, {s}, {}, c); }; };
        auto mine = own();
        mine.fx_jump = up;
        check(throws(jump({"EQ1", 0.1}), "RateDifferential") && throws(jump({kFx, -1.0}), "acima de -100%") && throws(jump(up, FundingScope::Portfolio), "NettingSet") && throws(bad(mine), "salto proprio"), "salto invalido recusado");
        check(throws(bad(third(0.0, 0.0, {{}, {}})), "sem a hazard") && throws(bad(third(1.2)), "fora de 0 a 1") && throws(bad(third(0.0, -0.1)), "fora de 0 a 1") &&
                  throws(bad(own(), FundingScope::Portfolio), "NettingSet") && throws([&] { cash_flows(m, {with(swap, own())}); }, "hazard do cliente") &&
                  throws(bad(third(0.0, 0.0, flat_curve(400.0))), "alta demais") &&
                  throws([&] { GenericEngine(m, {one({with(swap, third(0.1)), with(other, third(0.2))})}, {}, config(2)); }, "dois jeitos"), "definicao invalida e recusada");
    }
    {  // custo
        std::vector<GenericTrade> a, b;
        for (int k = 0; k < 40; ++k) {
            auto t = swap;
            t.id += std::to_string(k);
            a.push_back(t), b.push_back(k < 4 ? with(t, third(0.3)) : t);
        }
        auto cfg = config(1000);
        cfg.vega = true, cfg.n_threads = 4;
        std::printf("       40 swaps, deltas e vegas: %.2f s comuns, %.2f s com 4 extinguishers\n", GenericEngine(m, {one(a)}, {}, cfg).run(SensMode::Hybrid).seconds, GenericEngine(m, {one(b)}, {}, cfg).run(SensMode::Hybrid).seconds);
    }
    std::printf("\nTUDO OK (%d falhas)\n", g_failures);
    return g_failures != 0;
}

int main() {
    try {
        return run();
    } catch (const std::exception& e) {
        std::printf("[FALHOU] excecao: %s\n", e.what());
        return 1;
    }
}
