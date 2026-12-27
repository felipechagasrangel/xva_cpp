// Testes da perna flutuante: SOFR diário (1D) e Term SOFR (GenericFloatLeg).
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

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
static constexpr double kDay = 1.0 / kDaysPerYear;

static GenericMarket market() {
    sample::Size z;
    z.years = 4.0;
    GenericMarket m = sample::market(z);
    std::vector<double> s(m.curves[0].f0.size());
    for (std::size_t j = 0; j < s.size(); ++j) s[j] = 0.004 + 0.0002 * double(j % 12);
    m.curves.push_back(derived_curve("SOFR", "USD", s));  // projeção diferente do desconto (cupom cambial)
    return m;
}
static GenericConfig config(std::size_t paths, GridKind g = GridKind::Monthly) {
    GenericConfig c;
    c.n_paths = paths, c.grid = g;
    c.stable_draws = c.event_nodes = true;
    c.own.hazard = flat_curve(0.01);
    c.col_spread_rec = flat_curve(0.001), c.col_spread_post = flat_curve(0.0005);
    return c;
}
static GenericNettingSet one(GenericTrade t) {
    GenericNettingSet n;
    n.id = "N";
    n.trades = {std::move(t)};
    return n;
}
static GenericTrade leg_only(GenericFloatLeg l) {
    GenericTrade t;
    t.id = "L";
    t.floats = {std::move(l)};
    return t;
}
static GenericFloatLeg leg(const std::string& tenor, std::vector<double> dates, double start = 0.0, const std::string& curve = "SOFR") {
    GenericFloatLeg l;
    l.curve = curve, l.scalar = "USDBRL", l.notional = 1e6, l.tenor = tenor;
    l.pay_dates = std::move(dates), l.start = start;
    return l;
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
    const double fx = m.scalars[m.scalar("USDBRL")].S0;

    {  // ao par: projeção = desconto e sem spread, a perna vale o principal
        double worst = 0.0;
        for (const char* tn : {"1D", "1M", "3M", "6M", "12M"}) {
            const auto t = sofr_vs_cdi("S", "USD", "USDBRL", tn, 0.0, 2.0, 1e6, 1e6 * fx, true);
            worst = std::max(worst, std::fabs(GenericEngine(m, {one(t)}, {}, config(2)).dump_path(0).mtm[0]));
        }
        check(worst < 1e-6, fmt("SOFR e Term SOFR sem spread nascem ao par (|V| < %.0e)", worst));
    }
    for (const char* tn : {"1D", "3M"}) {
        // conta independente: refaz a perna a partir dos títulos, do câmbio e das taxas de cada cenário
        const bool term = tn[0] == '3';
        std::vector<double> dates{0.25, 0.5, 0.75, 1.0, 1.25};
        GenericFloatLeg l = leg(tn, dates, 0.0);
        l.spread = 0.0040;
        const GenericEngine e(m, {one(leg_only(l))}, {}, config(20000));
        const std::size_t P = m.curve("SOFR"), F = m.curve("USD"), X = m.scalar("USDBRL");
        double gap = 0.0, mean = 0.0, sq = 0.0;
        const std::size_t paths = 20000;
        const double V0 = e.dump_path(0).mtm[0];
        double pair = 0.0;
        for (std::size_t s = 0; s < paths; ++s) {
            struct Node { int day; double lnB, lnBp, x; std::vector<double> pe, ps, pf; };
            std::vector<Node> path;
            double lnBp = 0.0, last = 0.0;
            const bool detail = s < 40;
            double pv = 0.0;
            std::vector<double> R(dates.size(), 0.0), Bs(dates.size(), 0.0);
            e.observe_scenario(s, [&](const GenericEngine::MarketView& v) {
                const int day = e.nodes()[v.node];
                lnBp += last;
                Node n{day, v.log_b, lnBp, v.spot(X), {}, {}, {}};
                for (std::size_t j = 0; j < dates.size(); ++j) {
                    const int E = int(std::lround(dates[j] * 252)), S = E - 63, u = std::max(S - 2, 0);
                    if (day == S) Bs[j] = lnBp;
                    if (day == u) R[j] = v.bond(P, S) / v.bond(P, E);
                    if (day == E) {  // o que se paga de fato
                        const double alpha = 0.25 * 365 / 360, r = term ? R[j] : std::exp(lnBp - Bs[j]);
                        pv += std::exp(-v.log_b) * n.x * 1e6 * (r - 1.0 + 0.0040 * alpha + (j + 1 == dates.size() ? 1.0 : 0.0));
                    }
                    if (detail && day < E) {
                        n.pf.push_back(v.bond(F, E));
                        n.pe.push_back(term && day >= u ? R[j] : (day < S ? v.bond(P, S) : std::exp(lnBp - Bs[j])) / v.bond(P, E));
                    }
                }
                if (detail) path.push_back(n);
                const std::size_t i = v.node;
                last = i + 1 < e.nodes().size() ? -std::log(v.bond(P, e.nodes()[i + 1])) : 0.0;
            });
            if (detail) {
                const PathDump d = e.dump_path(s);
                std::size_t k = 0;
                for (const auto& n : path) {
                    if (k >= d.t.size() || std::lround(d.t[k] * 252) != n.day || n.pf.empty()) continue;
                    double v = 0.0;
                    const std::size_t first = dates.size() - n.pf.size();
                    for (std::size_t j = 0; j < n.pf.size(); ++j)
                        v += n.x * 1e6 * n.pf[j] * (n.pe[j] - 1.0 + 0.0040 * 0.25 * 365 / 360 + (first + j + 1 == dates.size() ? 1.0 : 0.0));
                    gap = std::max(gap, std::fabs(v - d.mtm[k]) / std::fabs(v));
                    ++k;
                }
            }
            pair += 0.5 * pv;
            if (s % 2) mean += pair, sq += pair * pair, pair = 0.0;
        }
        const double n = paths / 2.0;
        mean /= n;
        const double se = std::sqrt((sq / n - mean * mean) / n);
        check(gap < 1e-12, std::string(tn) + fmt(": MtM em todas as datas = conta feita a mao (%.0e)", gap));
        check(std::fabs(mean - V0) < 3.5 * se && se < 2e-3 * V0, std::string(tn) + fmt(": media do que se paga, descontada = V(0) (dif. %.1f erros padrao)", (mean - V0) / se));
    }
    {  // Term e 1D: iguais até o primeiro fixing, diferentes depois
        auto run = [&](const char* tn) { return GenericEngine(m, {one(leg_only(leg(tn, {1.5, 2.0}, 1.0)))}, {}, config(200)); };
        const GenericEngine a = run("1D"), b = run("6M");
        double before = 0.0, after = 0.0;
        for (std::size_t s = 0; s < 200; ++s) {
            const PathDump x = a.dump_path(s), y = b.dump_path(s);
            for (std::size_t k = 0; k < x.t.size(); ++k)
                (x.t[k] < 1.0 - 1e-9 ? before : after) = std::max(x.t[k] < 1.0 - 1e-9 ? before : after, std::fabs(x.mtm[k] / y.mtm[k] - 1.0));
        }
        check(before < 1e-13 && after > 1e-4, fmt("Term = 1D antes do fixing (%.0e); depois, ate %.2f%% de diferenca", before, 100 * after));
    }
    {  // deltas e vegas: híbrido = fita = bump
        for (int kind = 0; kind < 2; ++kind) {
            GenericNettingSet n;
            n.id = "N";
            n.trades = {sofr_vs_cdi("A", "SOFR", "USDBRL", "1D", 0.002, 2.0, 2e6, 2e6 * fx, true),
                        sofr_vs_cdi("B", "SOFR", "USDBRL", "3M", -0.001, 1.75, 3e6, 3e6 * fx * 1.02, false),
                        sofr_vs_cdi("C", "USD", "USDBRL", "6M", 0.0, 400 * kDay, 2e6, 2e6 * fx, true)};
            GenericFloatLeg dom = leg("3M", {0.75, 1.0}, 0.5, "NTNB");  // em moeda local, projetada em outra curva
            dom.scalar.clear(), dom.notional = -4e6;
            n.trades.push_back(leg_only(dom));
            if (kind) n.csa = sample::csa(sample::CsaKind::Threshold, 0.1);
            GenericConfig c = config(256);
            c.vega = true;
            const GenericEngine e(m, {n}, {}, c);
            const GenericResult h = e.run(SensMode::Hybrid), t = e.run(SensMode::FullTape);
            auto gap = [](double a, double b, double scale) { return std::fabs(a - b) / scale; };
            double d = 0.0, v = 0.0;
            const State *hs[] = {&h.dcva, &h.ddva, &h.dfva}, *ts[] = {&t.dcva, &t.ddva, &t.dfva};
            const VolState *hv[] = {&h.vcva, &h.vdva, &h.vfva}, *tv[] = {&t.vcva, &t.vdva, &t.vfva};
            for (int q = 0; q < 3; ++q)
                for (std::size_t k = 0; k < m.curves.size(); ++k) {
                    double big = 1e-9;
                    for (double x : ts[q]->curve[k]) big = std::max(big, std::fabs(x));
                    for (std::size_t j = 0; j < ts[q]->curve[k].size(); ++j) d = std::max(d, gap(hs[q]->curve[k][j], ts[q]->curve[k][j], big));
                    for (std::size_t f = 0; f < tv[q]->curve[k].size(); ++f) {
                        big = 1e-9;
                        for (double x : tv[q]->curve[k][f]) big = std::max(big, std::fabs(x));
                        for (std::size_t j = 0; j < tv[q]->curve[k][f].size(); ++j) v = std::max(v, gap(hv[q]->curve[k][f][j], tv[q]->curve[k][f][j], big));
                    }
                }
            const std::size_t x = m.scalar("USDBRL");
            d = std::max(d, gap(h.dcva.scalar[x], t.dcva.scalar[x], std::fabs(t.dcva.scalar[x])));
            v = std::max(v, gap(h.vcva.scalar[x], t.vcva.scalar[x], std::fabs(t.vcva.scalar[x])));
            // bump: uma direção paralela por curva e por conjunto de vols
            double b = 0.0;
            for (const char* cn : {"USD", "SOFR", "DI"}) {
                State dir = e.zero_state();
                for (double& y : dir.curve[m.curve(cn)]) y = 1.0;
                const BumpResult r = bump(e, dir, 1e-6);
                b = std::max({b, gap(dot(h.dcva, dir), r.dcva, std::fabs(r.dcva)), gap(dot(h.dfva, dir), r.dfva, std::fabs(r.dfva))});
            }
            VolState dv = e.zero_vols();
            for (auto& row : dv.curve[m.curve("USD")]) std::fill(row.begin() + 1, row.end(), 1.0);
            const BumpResult r = bump_vol(e, dv, 1e-6);
            b = std::max(b, gap(dot(h.vcva, dv), r.dcva, std::fabs(r.dcva)));
            check(d < 1e-9 && v < 1e-9 && b < 1e-4, std::string(kind ? "com CSA" : "sem CSA") + fmt(": delta hibrido = fita (%.0e), vega (%.0e), = bump (%.0e)", d, v, b));
        }
    }
    {  // a grade diária não acrescenta nada nos meses: a taxa do mês é a mesma o mês inteiro
        double worst = 0.0;
        const auto n = one(sofr_vs_cdi("A", "SOFR", "USDBRL", "1D", 0.0, 1.5, 1e6, 1e6 * fx, true));
        const GenericEngine a(m, {n}, {}, config(40)), b(m, {n}, {}, config(40, GridKind::Daily));
        for (std::size_t s = 0; s < 40; ++s) {
            const PathDump x = a.dump_path(s), y = b.dump_path(s);
            for (std::size_t k = 0; k < x.mtm.size(); ++k) worst = std::max(worst, std::fabs(x.mtm[k] - y.mtm[21 * k]));
        }
        check(worst < 1e-3, fmt("CDI e SOFR 1D: grade mensal = grade diaria nas datas mensais (R$ %.0e em 5 milhoes)", worst));
    }
    for (const char* tn : {"1D", "3M"}) {  // envelhecer dia a dia: sem choque, V cresce à taxa do dia
        GenericMarket mk = m;
        for (auto& c : mk.curves) {  // curvas planas: o dia seguinte é o mesmo mercado, só o câmbio anda
            for (double& f : c.f0) f = c.name == "DI" ? 0.13 : 0.035;
            for (double& f : c.spread) f = 0.004;
        }
        std::optional<GenericTrade> t = leg_only(leg(tn, {40 * kDay, 103 * kDay, 166 * kDay}, -23 * kDay));
        t->floats[0].fixings = {0.041};
        t->floats[0].accrued = 1.0037;
        t->floats[0].spread = 0.003;
        const std::size_t x = mk.scalar("USDBRL");
        double worst = 0.0, V = GenericEngine(mk, {one(*t)}, {}, config(2)).dump_path(0).mtm[0];
        int paid = 0, days = 0;
        for (; days < 165; ++days) {
            GenericMarket next = mk;
            next.scalars[x].S0 *= std::exp((0.13 - 0.035) * kDay);
            t = age(*t, 1, next, mk);
            const double W = GenericEngine(next, {one(*t)}, {}, config(2)).dump_path(0).mtm[0];
            const bool cash = std::any_of(t->floats[0].pay_dates.begin(), t->floats[0].pay_dates.end(), [](double d) { return d == 0.0; });
            if (cash) ++paid; else worst = std::max(worst, std::fabs(W / (V * std::exp(0.13 * kDay)) - 1.0));
            V = W, mk = next;
        }
        t = age(*t, 1, mk, mk);
        check(worst < 1e-12 && paid == 2 && !t, std::string(tn) + fmt(": %.0f dias, cruzando fixing, inicio e pagamento, sem salto (%.0e)", days, worst));
    }
    {
        auto build = [&](GenericFloatLeg l, GenericConfig c = config(2)) { return [=, &m] { GenericEngine(m, {one(leg_only(l))}, {}, c); }; };
        GenericFloatLeg past = leg("3M", {50 * kDay, 113 * kDay}, -13 * kDay);
        GenericConfig grid = config(2);
        grid.event_nodes = false;
        bool ok = throws(build(leg("3M", {0.5, 1.0})), "tenor 3M") && throws(build(leg("6M", {0.5, 0.75})), "tenor 6M") &&
                  throws(build(leg("3X", {0.25})), "tenor invalido") && throws(build(past), "fixing passado") &&
                  throws(build(leg("3M", {0.25}, 0.0, "DI")), "bases diferentes") && throws(build(leg("3M", {0.25, 0.5}), grid), "fora da grade");
        past.fixings = {0.04};
        build(past)();
        build(leg("6M", {0.25, 0.75}))();  // primeiro período curto: permitido
        check(ok, "tenor incompativel, fixing passado sem valor e curvas de bases diferentes recusados");
        check(tenor_months("1D") == 0 && tenor_months("12M") == 12 && tenor_months("1Y") == 12, "tenor: 1D, 12M, 1Y");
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
