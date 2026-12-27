// NDF asiático e opção sobre a média (GenericFlow::average): preço, exposição na grade mensal, deltas, vegas e envelhecimento.
#include <cmath>
#include <cstdio>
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

static GenericMarket market() {
    sample::Size z;
    z.years = 3.0;
    return sample::market(z);
}
static GenericConfig config(std::size_t paths, GridKind g = GridKind::Monthly) {
    GenericConfig c;
    c.n_paths = paths, c.grid = g;
    c.stable_draws = c.event_nodes = true;
    c.own.hazard = flat_curve(0.01);
    return c;
}
static GenericNettingSet one(std::vector<GenericTrade> t) {
    GenericNettingSet n;
    n.id = "N", n.trades = std::move(t);
    return n;
}
static double v0(const GenericMarket& m, const GenericTrade& t) { return GenericEngine(m, {one({t})}, {}, config(2)).dump_path(0).mtm[0]; }
template <class F>
static bool throws(F&& f, const char* word) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        return std::string(e.what()).find(word) != std::string::npos;
    }
    return false;
}

// max(A - K, 0) por Monte Carlo com sorteio diário, com a média geométrica (preço fechado) como variável de controle.
struct Mc {
    double price, se;
};
static Mc daily_mc(double S0, double carry, double vol, int first, int n, double K, int paths) {
    std::mt19937_64 rng(7);
    std::normal_distribution<double> N01;
    const double b = carry - 0.5 * vol * vol, s1 = vol * std::sqrt(kDay), s0 = vol * std::sqrt(first * kDay);
    double mg = std::log(S0) + b * kDay * (first + 0.5 * (n - 1)), var = first * kDay;
    for (int j = 1; j < n; ++j) var += kDay * (1.0 - double(j) / n) * (1.0 - double(j) / n);
    const double sg = vol * std::sqrt(var), d = (mg - std::log(K)) / sg + sg;
    const double exact = std::exp(mg + 0.5 * sg * sg) * aad::normal_cdf(d) - K * aad::normal_cdf(d - sg);
    double m = 0.0, q = 0.0;
    std::vector<double> z(static_cast<std::size_t>(n));
    for (int p = 0; p < paths; ++p) {
        for (double& x : z) x = N01(rng);
        double pair = 0.0;
        for (double sign : {1.0, -1.0}) {
            double l = std::log(S0) + b * first * kDay + sign * s0 * z[0], a = std::exp(l), g = l;
            for (int j = 1; j < n; ++j) l += b * kDay + sign * s1 * z[static_cast<std::size_t>(j)], a += std::exp(l), g += l;
            pair += 0.5 * (std::max(a / n - K, 0.0) - std::max(std::exp(g / n) - K, 0.0));
        }
        m += pair, q += pair * pair;
    }
    m /= paths;
    return {m + exact, std::sqrt((q / paths - m * m) / paths)};
}

// max(S(T) - média, 0) com T no último dia da média, dado o que já fixou (`known`, `done` dias). Sorteio diário e, sem nada
// fixado, controle por Margrabe exato com a média geométrica.
static Mc floating_mc(double S0, double carry, double vol, int first, int n, double known, int done, int paths) {
    std::mt19937_64 rng(11);
    std::normal_distribution<double> N01;
    const double b = carry - 0.5 * vol * vol, s1 = vol * std::sqrt(kDay), s0 = vol * std::sqrt(first * kDay), T = (first + n - 1) * kDay;
    double mg = std::log(S0) + b * kDay * (first + 0.5 * (n - 1)), var = first * kDay, gap = 0.0;
    for (int j = 1; j < n; ++j) var += kDay * (1.0 - double(j) / n) * (1.0 - double(j) / n), gap += kDay * double(j) / n * double(j) / n;
    const double F = S0 * std::exp(carry * T), G = std::exp(mg + 0.5 * vol * vol * var), sd = vol * std::sqrt(gap), d = std::log(F / G) / sd + 0.5 * sd;
    const double exact = done ? 0.0 : F * aad::normal_cdf(d) - G * aad::normal_cdf(d - sd);
    double m = 0.0, q = 0.0;
    std::vector<double> z(static_cast<std::size_t>(n));
    for (int p = 0; p < paths; ++p) {
        for (double& x : z) x = N01(rng);
        double pair = 0.0;
        for (double sign : {1.0, -1.0}) {
            double l = std::log(S0) + b * first * kDay + sign * s0 * z[0], a = std::exp(l), g = l;
            for (int j = 1; j < n; ++j) l += b * kDay + sign * s1 * z[static_cast<std::size_t>(j)], a += std::exp(l), g += l;
            pair += 0.5 * (std::max(std::exp(l) - (known + a) / (n + done), 0.0) - (done ? 0.0 : std::max(std::exp(l) - std::exp(g / n), 0.0)));
        }
        m += pair, q += pair * pair;
    }
    m /= paths;
    return {m + exact, std::sqrt((q / paths - m * m) / paths)};
}

static int run() {
    const GenericMarket m = market();
    const std::size_t X = m.scalar(kFx);
    const double fx = m.scalars[X].S0, Q = 1e6;

    {  // média de um dia = produto comum, em preço e em XVA
        GenericConfig c = config(400);
        c.vega = true;
        double w = 0.0;
        for (int kind = 0; kind < 3; ++kind) {
            const double T = 200 * kDay;
            const GenericTrade a = kind == 0 ? asian_forward_on("A", "DI", kFx, 5.6, daily_average(T, 1), T, Q)
                                             : asian_option_on("A", "DI", kFx, 5.6, daily_average(T, 1), T, Q, kind == 1);
            const GenericTrade b = kind == 0 ? forward_on("A", "DI", kFx, 5.6, T, T, Q) : option_on("A", "DI", kFx, 5.6, T, Q, kind == 1);
            const GenericResult x = GenericEngine(m, {one({a})}, {}, c).run(SensMode::Hybrid), y = GenericEngine(m, {one({b})}, {}, c).run(SensMode::Hybrid);
            auto near = [&](double p, double q) { w = std::max(w, std::fabs(p - q) / (1.0 + std::fabs(q))); };
            near(x.cva, y.cva), near(x.dva, y.dva), near(x.fva, y.fva), near(x.dcva.scalar[X], y.dcva.scalar[X]), near(x.vcva.scalar[X], y.vcva.scalar[X]);
        }
        check(w < 1e-9, fmt("media de 1 dia = NDF, call e put comuns: XVA, delta e vega (%.0e)", w));
    }
    {  // NDF: a média dos forwards de cada dia, com datas em qualquer lugar do mês
        double worst = 0.0;
        for (int n : {5, 21, 63, 300}) {
            const double T = 311 * kDay, P = 313 * kDay;
            double want = 0.0;
            for (const auto& a : daily_average(T, n)) want += a.weight * v0(m, forward_on("F", "DI", kFx, 5.5, a.t, P, Q));
            worst = std::max(worst, std::fabs(v0(m, asian_forward_on("A", "DI", kFx, 5.5, daily_average(T, n), P, Q)) / want - 1.0));
            const double fl = v0(m, asian_floating_forward_on("L", "DI", kFx, T, daily_average(T, n), P, Q));
            const double sum = fl + v0(m, asian_forward_on("A", "DI", kFx, 5.5, daily_average(T, n), P, Q)), fwd = v0(m, forward_on("F", "DI", kFx, 5.5, T, P, Q));
            worst = std::max(worst, std::fabs(sum / fwd - 1.0));
        }
        check(worst < 1e-10, fmt("NDF asiatico = media dos NDFs de cada dia; strike flutuante = forward - media (%.0e)", worst));
    }
    {  // Levy contra Monte Carlo diário
        GenericMarket flat = m;
        for (auto& c : flat.curves)
            for (double& f : c.f0) f = c.name == "DI" ? 0.13 : 0.035;
        for (auto& c : flat.curves)  // a simulacao de referencia so tem cambio
            for (auto& r : c.vol) std::fill(r.begin(), r.end(), 0.0);
        double worst = 0.0;
        std::printf("       opcao de compra sobre a media, erro de Levy em bp do notional\n");
        struct Case {
            int first, n;
            double vol, k;
        };
        for (const Case& q : {Case{1, 21, 0.16, 1.0}, {106, 21, 0.16, 1.0}, {64, 63, 0.16, 1.0}, {1, 252, 0.16, 1.0}, {1, 252, 0.16, 1.1}, {1, 252, 0.30, 1.0}, {1, 252, 0.30, 1.3}}) {
            flat.scalars[X].vol = q.vol;
            const double T = (q.first + q.n - 1) * kDay, K = q.k * fx;
            const Mc r = daily_mc(fx, 0.095, q.vol, q.first, q.n, K, 20000);
            const double v = v0(flat, asian_option_on("O", "DI", kFx, K, daily_average(T, q.n), T, 1.0, true)) / std::exp(-0.13 * T);
            const double e = (v - r.price) / fx * 1e4, se = r.se / fx * 1e4;
            std::printf("       media de %3d dias, vol %2.0f%%, strike %3.0f%%   MC %7.2f   Levy %+6.2f   (erro do MC %.2f)\n", q.n, 100 * q.vol, 100 * q.k, r.price / fx * 1e4, e, se);
            if (q.vol < 0.2) worst = std::max(worst, std::fabs(e) - 3.0 * se);
        }
        check(worst < 3.0, fmt("Levy a menos de 3 bp do Monte Carlo com vol de 16%% (%.2f)", worst));
    }
    {  // strike flutuante contra Monte Carlo diário
        GenericMarket flat = m;
        for (auto& c : flat.curves)
            for (double& f : c.f0) f = c.name == "DI" ? 0.13 : 0.035;
        for (auto& c : flat.curves)
            for (auto& r : c.vol) std::fill(r.begin(), r.end(), 0.0);
        double worst = 0.0;
        std::printf("       opcao de compra com strike = media, erro em bp do notional\n");
        struct Case {
            int first, n;
            double vol;
            int done;
            double level;
        };
        for (const Case& q : {Case{1, 21, 0.16, 0, 1.0}, {232, 21, 0.16, 0, 1.0}, {190, 63, 0.16, 0, 1.0}, {1, 252, 0.16, 0, 1.0}, {1, 252, 0.30, 0, 1.0},
                              {1, 12, 0.16, 9, 1.01}, {1, 40, 0.16, 212, 0.97}, {1, 1, 0.16, 20, 1.0}}) {
            flat.scalars[X].vol = q.vol;
            const double T = (q.first + q.n - 1) * kDay, S = fx * q.level;
            auto avg = daily_average(T, q.n);
            for (int j = 0; j < q.done; ++j) avg.insert(avg.begin(), {-j * kDay, 0.0, S});
            for (auto& a : avg) a.weight = 1.0 / double(avg.size());
            const Mc r = floating_mc(fx, 0.095, q.vol, q.first, q.n, S * q.done, q.done, q.done ? 200000 : 20000);
            const double v = v0(flat, asian_floating_option_on("O", "DI", kFx, T, avg, T, 1.0, true)) / std::exp(-0.13 * T);
            const double e = (v - r.price) / fx * 1e4, se = r.se / fx * 1e4;
            std::printf("       media de %3d dias (%3d ja fixados), comeca em %3d, vol %2.0f%%   MC %7.2f   formula %+6.2f   (erro do MC %.2f)\n", q.n + q.done, q.done, q.first, 100 * q.vol, r.price / fx * 1e4, e, se);
            if (q.vol < 0.2) worst = std::max(worst, std::fabs(e) - 3.0 * se);
        }
        check(worst < 3.0, fmt("strike flutuante a menos de 3 bp do Monte Carlo com vol de 16%% (%.2f)", worst));
    }
    {  // paridade, e o caso sem opcionalidade: média de um dia só, no próprio t_fix
        double w = 0.0;
        for (int lag : {0, 5}) {
            const double T = 90 * kDay, P = 92 * kDay;
            auto avg = daily_average(T - lag * kDay, 50);
            const double c = v0(m, asian_floating_option_on("C", "DI", kFx, T, avg, P, Q, true)), p = v0(m, asian_floating_option_on("P", "DI", kFx, T, avg, P, Q, false));
            w = std::max(w, std::fabs(c - p - v0(m, asian_floating_forward_on("F", "DI", kFx, T, avg, P, Q))) / Q);
        }
        const double T = 90 * kDay;
        const GenericResult z = GenericEngine(m, {one({asian_floating_option_on("Z", "DI", kFx, T, daily_average(T, 1), T, Q, true)})}, {}, config(64)).run(SensMode::Hybrid);
        check(w < 1e-10 && std::fabs(z.cva) < 1e-6 && std::isfinite(z.dcva.scalar[X]), fmt("strike flutuante: call - put = NDF (%.0e); media de 1 dia no vencimento vale zero", w));
    }
    {  // paridade e média em andamento: o que fixou abate o strike
        auto avg = daily_average(12 * kDay, 12);
        for (int j = 0; j < 9; ++j) avg.insert(avg.begin(), {-j * kDay, 0.0, fx * (1.0 + 0.002 * j)});
        for (auto& a : avg) a.weight = 1.0 / double(avg.size());
        double w = 0.0;
        for (double K : {0.2 * fx, 0.97 * fx, 1.02 * fx}) {
            const double T = 14 * kDay, c = v0(m, asian_option_on("C", "DI", kFx, K, avg, T, Q, true)), p = v0(m, asian_option_on("P", "DI", kFx, K, avg, T, Q, false));
            w = std::max(w, std::fabs(c - p - v0(m, asian_forward_on("F", "DI", kFx, K, avg, T, Q))) / Q);
            if (K < 0.3 * fx) w = std::max(w, std::fabs(p) / Q);
        }
        check(w < 1e-10, fmt("call - put = NDF, com 9 de 21 dias ja fixados (%.0e)", w));
    }
    {  // grade mensal sem nós diários x grade diária, com os mesmos cenários
        const std::vector<GenericTrade> t = {asian_forward_on("A", "DI", kFx, 5.7, daily_average(250 * kDay, 63), 252 * kDay, Q),
                                             asian_option_on("B", "DI", kFx, 5.8, daily_average(330 * kDay, 126), 332 * kDay, Q, true),
                                             asian_floating_option_on("C", "DI", kFx, 330 * kDay, daily_average(330 * kDay, 126), 332 * kDay, Q, true)};
        for (std::size_t k = 0; k < 3; ++k) {
            const GenericEngine a(m, {one({t[k]})}, {}, config(2000)), b(m, {one({t[k]})}, {}, config(2000, GridKind::Daily));
            const GenericResult x = a.run(), y = b.run();
            double worst = 0.0, big = 0.0;
            for (std::size_t e = 0; e + 1 < x.t.size(); ++e) {
                const std::size_t d = static_cast<std::size_t>(std::lround(x.t[e] * kDaysPerYear));
                big = std::max(big, y.sets[0].epe[d]), worst = std::max(worst, std::fabs(x.sets[0].epe[e] - y.sets[0].epe[d]));
            }
            // martingal: o valor descontado, em média, não anda
            double drift = 0.0;
            for (std::size_t e = 0; e + 1 < x.t.size(); ++e)
                drift = std::max(drift, std::fabs(x.sets[0].epe[e] - x.sets[0].ene[e] - (x.sets[0].epe[0] - x.sets[0].ene[0])));
            check(worst < 0.01 * big && drift < 0.02 * Q * fx * 0.16, std::string(k == 0 ? "NDF" : k == 1 ? "opcao" : "strike flutuante") +
                  fmt(": EPE mensal x diaria, dif. maxima de %.2f%% do pico; valor descontado anda %.2f%% do notional", 100 * worst / big, 100 * drift / (Q * fx)));
        }
    }
    for (int kind = 0; kind < 2; ++kind) {  // deltas e vegas: híbrido = fita = bump
        auto running = daily_average(30 * kDay, 30);  // média que já começou
        for (int j = 0; j < 12; ++j) running.insert(running.begin(), {-j * kDay, 0.0, fx * (1.01 - 0.001 * j)});
        for (auto& a : running) a.weight = 1.0 / 42;
        GenericNettingSet n = one({asian_forward_on("A", "DI", kFx, 5.6, daily_average(250 * kDay, 63), 252 * kDay, Q),
                                   asian_option_on("B", "DI", kFx, 5.7, daily_average(330 * kDay, 126), 332 * kDay, 2 * Q, true),
                                   asian_option_on("C", "DI", kFx, 5.5, daily_average(170 * kDay, 21), 170 * kDay, -2 * Q, false),
                                   asian_option_on("D", "DI", kFx, 5.4, running, 32 * kDay, 3 * Q, true),
                                   asian_option_on("E", "DI", "EQ1", 60.0, daily_average(280 * kDay, 40), 281 * kDay, 1e5, true),
                                   asian_floating_option_on("G", "DI", kFx, 250 * kDay, daily_average(247 * kDay, 63), 252 * kDay, 4 * Q, true),
                                   asian_floating_option_on("H", "DI", kFx, 33 * kDay, running, 45 * kDay, 5 * Q, false),
                                   asian_floating_option_on("I", "DI", "EQ1", 280 * kDay, daily_average(280 * kDay, 90), 281 * kDay, 2e5, false)});
        if (kind) n.csa = sample::csa(sample::CsaKind::Threshold, 0.1);
        GenericConfig c = config(256);
        c.vega = true;
        const GenericEngine e(m, {n}, {}, c);
        const GenericResult h = e.run(SensMode::Hybrid), t = e.run(SensMode::FullTape);
        double d = 0.0, v = 0.0, b = 0.0;
        auto gap = [](double a, double q, double scale) { return std::fabs(a - q) / std::max(scale, 1e-9); };
        const State *hs[] = {&h.dcva, &h.ddva, &h.dfva}, *ts[] = {&t.dcva, &t.ddva, &t.dfva};
        const VolState *hv[] = {&h.vcva, &h.vdva, &h.vfva}, *tv[] = {&t.vcva, &t.vdva, &t.vfva};
        for (int q = 0; q < 3; ++q) {
            for (std::size_t k = 0; k < m.curves.size(); ++k) {
                double big = 0.0;
                for (double x : ts[q]->curve[k]) big = std::max(big, std::fabs(x));
                for (std::size_t j = 0; j < ts[q]->curve[k].size(); ++j) d = std::max(d, gap(hs[q]->curve[k][j], ts[q]->curve[k][j], big));
                for (std::size_t f = 0; f < tv[q]->curve[k].size(); ++f) {
                    big = 0.0;
                    for (double x : tv[q]->curve[k][f]) big = std::max(big, std::fabs(x));
                    for (std::size_t j = 0; j < tv[q]->curve[k][f].size(); ++j) v = std::max(v, gap(hv[q]->curve[k][f][j], tv[q]->curve[k][f][j], big));
                }
            }
            for (const std::string& s : {kFx, std::string("EQ1")}) {
                const std::size_t x = m.scalar(s);
                d = std::max(d, gap(hs[q]->scalar[x], ts[q]->scalar[x], std::fabs(ts[q]->scalar[x])));
                v = std::max(v, gap(hv[q]->scalar[x], tv[q]->scalar[x], std::fabs(tv[q]->scalar[x])));
            }
        }
        for (const char* cn : {"USD", "DI"}) {
            State dir = e.zero_state();
            for (double& y : dir.curve[m.curve(cn)]) y = 1.0;
            const BumpResult r = bump(e, dir, 1e-6);
            b = std::max({b, gap(dot(h.dcva, dir), r.dcva, std::fabs(r.dcva)), gap(dot(h.dfva, dir), r.dfva, std::fabs(r.dfva))});
        }
        State ds = e.zero_state();
        ds.scalar[X] = 1.0;
        VolState dv = e.zero_vols();
        dv.scalar[X] = 1.0;
        const BumpResult rs = bump(e, ds, 1e-6), rv = bump_vol(e, dv, 1e-6);
        b = std::max({b, gap(dot(h.dcva, ds), rs.dcva, std::fabs(rs.dcva)), gap(dot(h.vcva, dv), rv.dcva, std::fabs(rv.dcva)), gap(dot(h.vfva, dv), rv.dfva, std::fabs(rv.dfva))});
        check(d < 1e-8 && v < 1e-8 && b < 1e-4, std::string(kind ? "com CSA" : "sem CSA") + fmt(": delta hibrido = fita (%.0e), vega (%.0e), = bump (%.0e)", d, v, b));
    }
    {  // envelhecer dia a dia pelo forward: o NDF rende a taxa do dia, sem salto quando a média fixa
        GenericMarket mk = m;
        for (auto& c : mk.curves)
            for (double& f : c.f0) f = c.name == "DI" ? 0.13 : 0.035;
        for (auto& c : mk.curves)  // juros parados: sem o ajuste do atraso do fixing, que muda a cada dia
            for (auto& r : c.vol) std::fill(r.begin(), r.end(), 0.0);
        std::optional<GenericTrade> t = asian_forward_on("A", "DI", kFx, 5.0, daily_average(70 * kDay, 40), 72 * kDay, Q),
                                    o = asian_option_on("O", "DI", kFx, 5.0, daily_average(70 * kDay, 40), 72 * kDay, Q, true),
                                    g = asian_floating_option_on("G", "DI", kFx, 70 * kDay, daily_average(70 * kDay, 40), 72 * kDay, Q, true);
        double worst = 0.0, V = v0(mk, *t), sum = 0.0, last = 0.0;
        for (int d = 0; d < 71; ++d) {
            GenericMarket next = mk;
            next.scalars[X].S0 *= std::exp(0.095 * kDay);
            t = age(*t, 1, next, mk), o = age(*o, 1, next, mk), g = age(*g, 1, next, mk);
            if (d + 1 == 70) last = next.scalars[X].S0;
            if (d + 1 > 30 && d + 1 <= 70) sum += next.scalars[X].S0 / 40.0;
            const double W = v0(next, *t);
            worst = std::max(worst, std::fabs(W / (V * std::exp(0.13 * kDay)) - 1.0));
            V = W, mk = next;
        }
        const double paid = Q * (sum - 5.0) * std::exp(-0.13 * kDay);
        check(worst < 1e-11 && std::fabs(V / paid - 1.0) < 1e-10 && std::fabs(v0(mk, *o) / paid - 1.0) < 1e-10 &&
                  std::fabs(v0(mk, *g) / (Q * (last - sum) * std::exp(-0.13 * kDay)) - 1.0) < 1e-9 && !age(*t, 1, mk, mk),
              fmt("71 dias, 40 fixings, sem salto (%.0e); no fim, NDF e opcoes valem a media realizada", worst));
    }
    {  // explain com a média em andamento: fecha, e o fixing do dia não deixa resíduo
        sample::DailyBooks w({1}, 3);
        Snapshot a = w.now();
        Snapshot b = w.next(false);
        auto& s = a.books[0].sets[0];
        const std::size_t x = a.market.scalar(kFx);
        const double S = a.market.scalars[x].S0;
        auto avg = daily_average(20 * kDay, 20);
        avg.insert(avg.begin(), {0.0, 0.0, S});
        for (auto& q : avg) q.weight = 1.0 / 21;
        s.set.csa.reset();
        s.set.trades = {asian_forward_on("A", "DI", kFx, S, avg, 22 * kDay, Q), asian_option_on("B", "DI", kFx, S, daily_average(200 * kDay, 63), 202 * kDay, 2 * Q, true),
                         asian_floating_option_on("C", "DI", kFx, 20 * kDay, avg, 22 * kDay, 3 * Q, true)};
        RatedSet c = s;
        for (auto& t : c.set.trades) t = *age(t, 1, b.market, a.market);
        const GenericConfig cfg = sample::daily_config(500);
        const SetRun p0 = official_run(a, s, cfg), c0 = official_run(b, c, cfg);
        const SetExplain e = explain_set(a, &s, &p0, b, &c, &c0, market_moves(a, b), cfg);
        Va4 sum = e.previous;
        double other = 0.0, moved = 0.0, left = 0.0;
        for (const auto& r : e.rows) {
            add(sum, r.actual);
            if (r.effect == Effect::Other) other = std::fabs(total(r.actual));
            if (r.effect == Effect::Delta || r.effect == Effect::Vol) moved += std::fabs(total(r.actual)), left += std::fabs(total(r.actual) - total(r.predicted) - total(r.convexity));
        }
        check(std::fabs(total(sum) - total(e.current)) < 1e-8 && other < 1e-8 && left < 0.05 * moved,
              fmt("explain fecha com media em andamento (sobra %.2f%% do efeito de mercado)", 100 * left / moved));
    }
    {
        const auto rows = cash_flows(m, {asian_forward_on("A", "DI", kFx, 5.6, daily_average(100 * kDay, 21), 102 * kDay, Q)});
        check(rows.size() == 2 && rows[0].indexer == kFx && std::fabs(rows[0].pv + rows[1].pv - v0(m, asian_forward_on("A", "DI", kFx, 5.6, daily_average(100 * kDay, 21), 102 * kDay, Q))) < 1e-6,
              "agenda de fluxos soma o MtM");
        auto build = [&](std::vector<AverageFixing> a, double pay = 0.5) { return [=, &m] { v0(m, asian_forward_on("A", "DI", kFx, 5.6, a, pay, Q)); }; };
        check(throws(build({{-kDay, 0.5, {}}, {0.25, 0.5, {}}}), "passado sem valor") && throws(build({{0.25, 0.5, 5.4}}), "dia futuro") &&
                  throws(build({{0.25, 0.5, {}}, {0.25, 0.5, {}}}), "fora de ordem") && throws(build({{0.25, 1.0, {}}}, 50 * kDay), "depois do pagamento") &&
                  throws([&] { v0(m, asian_floating_option_on("A", "DI", kFx, 50 * kDay, daily_average(60 * kDay, 5), 62 * kDay, Q, true)); }, "ate t_fix") &&
                  throws(build({{0.25, 0.0, {}}}), "peso") && throws([] { daily_average(10 * kDay, 11); }, "media"),
              "media mal definida e recusada");
    }
    std::printf(g_failures ? "\n%d FALHA(S)\n" : "\nTUDO OK (%d falhas)\n", g_failures);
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
