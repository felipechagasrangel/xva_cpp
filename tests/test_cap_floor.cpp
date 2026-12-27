// Cap e floor de CDI, SOFR diario e Term SOFR no Monte Carlo HJM (GenericFloatLeg::option)
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>

#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/hjm_calibration.hpp"
#include "qf/xasset/views.hpp"

using namespace qf::xa::gmc;

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "[ OK  ]" : "[FALHOU]", what.c_str());
    if (!ok) ++g_failures;
}
static std::string fmt(const char* f, double a, double b = 0.0, double c = 0.0, double d = 0.0) {
    char s[256];
    std::snprintf(s, sizeof s, f, a, b, c, d);
    return s;
}
static bool throws(const std::function<void()>& f, const char* part) {
    try { f(); } catch (const std::exception& e) { return std::string(e.what()).find(part) != std::string::npos; }
    return false;
}
static GenericMarket market(double years = 4.0) {
    sample::Size z;
    z.years = years;
    GenericMarket m = sample::market(z);
    m.curves.push_back(derived_curve("SOFR", "USD", std::vector<double>(m.curves[0].f0.size(), -0.003)));
    return m;
}
static GenericNettingSet one(std::vector<GenericTrade> t) {
    GenericNettingSet n;
    n.id = "NS", n.trades = std::move(t), n.hazard = StepCurve{{1, 3}, {0.03, 0.04, 0.05}};
    return n;
}
static double black(double F, double K, double sd, double w) {
    const double d = std::log(F / K) / sd + 0.5 * sd;
    return w * (F * aad::normal_cdf(w * d) - K * aad::normal_cdf(w * (d - sd)));
}
constexpr auto Cap = RateOption::Cap, Floor = RateOption::Floor;

static int run() {
    const GenericMarket m = market();
    const std::size_t DI = m.curve("DI"), US = m.curve("USD"), SO = m.curve("SOFR"), X = m.scalar("USDBRL");
    const double fx = m.scalars[X].S0, N = 1e7;
    GenericConfig cfg;
    cfg.n_paths = 64, cfg.event_nodes = cfg.stable_draws = true, cfg.pfe = false, cfg.own.hazard = flat_curve(0.015);
    auto dump = [&](const GenericTrade& t, std::size_t path = 0) { return GenericEngine(m, {one({t})}, {}, cfg).dump_path(path); };
    auto P = [&](const char* c, double T) { return T > 0.0 ? std::exp(-zero_rate(m, c, T) * T) : 1.0; };
    auto atm = [&](const char* c, double S, double E) { return std::pow(P(c, S) / P(c, E), 1.0 / (E - S)) - 1.0; };
    const double kd = atm("DI", 0, 2);

    {  // contra Black com a vol normal da calibracao: outra formula, escrita para calibrar
        double worst = 0.0;
        for (double w : {1.0, -1.0})
            for (double K : {0.8, 1.0, 1.25})
                for (auto [S, E] : {std::pair{0.5, 0.75}, {1.0, 1.25}, {3.0, 3.25}}) {
                    const double g = std::log(P("USD", S) / P("USD", E)), k = K * std::expm1(g) / (365.0 / 360 * (E - S));
                    GenericTrade t = sofr_option("t", "USD", "USDBRL", "3M", w > 0 ? Cap : Floor, k, E, N, 0.25, 0);
                    t.floats[0].start = S, t.floats[0].pay_dates = {E};
                    const double sd = model_rate_vol(m, US, S, E - S) * (E - S) * std::sqrt(S);
                    worst = std::max(worst, std::fabs(dump(t).mtm[0] / (N * fx * P("USD", E) * black(std::exp(g), 1 + k * 365.0 / 360 * (E - S), sd, w)) - 1));
                }
        check(worst < 1e-9, fmt("Term SOFR = Black com a vol normal de hjm_calibration (%.0e)", worst));
    }
    {  // contra a simulacao do contrato, sem formula: acumula, exerce, converte e desconta
        const double Tc = 2.0;
        struct Case { const char* name; GenericTrade t; };
        std::vector<Case> cases;
        for (double q : {0.9, 1.0, 1.15}) {
            cases.push_back({"cap de CDI, um pagamento", cdi_option("t", "DI", Cap, q * kd, Tc, N, Tc)});
            cases.push_back({"floor de CDI, semestral", cdi_option("t", "DI", Floor, q * kd, Tc, N, 0.5)});
            cases.push_back({"cap de SOFR 1D", sofr_option("t", "SOFR", "USDBRL", "1D", Cap, q * 0.036, Tc, N, 0.5)});
            cases.push_back({"floor de Term SOFR 6M", sofr_option("t", "SOFR", "USDBRL", "6M", Floor, q * 0.036, Tc, N)});
        }
        GenericConfig big = cfg;
        big.n_paths = 40000, big.intramonth = false;  // a simulacao nao anda dentro do mes: compara com a mesma variancia
        double worst = 0.0;
        std::string line;
        for (const auto& c : cases) {
            const GenericEngine e(m, {one({c.t})}, {}, big);
            const auto& l = c.t.floats[0];
            const bool term = l.tenor != "1D", cdi = l.scalar.empty();
            const std::size_t p = m.curve(l.curve), base = m.base_of(p);
            const double w = l.option == Cap ? 1.0 : -1.0;
            double s1 = 0.0, s2 = 0.0;
            for (std::size_t s = 0; s < big.n_paths; s += 2) {
                double pair = 0.0;
                for (std::size_t a = 0; a < 2; ++a) {
                    std::map<int, double> acc, bond, B, spot;  // por dia
                    double lnp = 0.0;
                    int before = 0;
                    double rate = 0.0;
                    e.observe_scenario(s + a, [&](const GenericEngine::MarketView& v) {
                        const int d = e.nodes()[v.node];
                        lnp += rate * (d - before) / double(kDaysPerYear), before = d;
                        acc[d] = lnp, B[d] = v.log_b, spot[d] = cdi ? 1.0 : v.spot(X);
                        const std::size_t b = static_cast<std::size_t>(d / kDaysPerBucket);
                        rate = b < m.curves[base].f0.size() ? (*v.f)[base][b] + (m.curves[p].derived() ? m.curves[p].spread[b] : 0.0) : 0.0;
                        if (term)
                            for (std::size_t j = 0; j < l.pay_dates.size(); ++j) {
                                const int S = int(std::lround((j ? l.pay_dates[j - 1] : l.start) * 252)), E = int(std::lround(l.pay_dates[j] * 252));
                                if (d == std::max(0, S - 2)) bond[E] = v.bond(p, S) / v.bond(p, E);
                            }
                    });
                    double S = l.start;
                    for (double E : l.pay_dates) {
                        const int ds = int(std::lround(S * 252)), de = int(std::lround(E * 252));
                        const double R = term ? bond.at(de) : std::exp(acc.at(de) - acc.at(ds));
                        const double K = cdi ? std::pow(1 + l.strike, E - S) : 1 + l.strike * 365.0 / 360 * (E - S);
                        pair += 0.5 * N * std::max(w * (R - K), 0.0) * spot.at(de) * std::exp(-B.at(de));
                        S = E;
                    }
                }
                s1 += pair, s2 += pair * pair;
            }
            const double n = double(big.n_paths / 2), mean = s1 / n, se = std::sqrt((s2 / n - mean * mean) / n), v = e.dump_path(0).mtm[0];
            worst = std::max(worst, std::fabs(v - mean) / se);
            if (&c - cases.data() < 4) line += fmt("%.0f x %.0f; ", v, mean);
        }
        std::printf("        formula x simulacao do contrato, R$: %s\n", line.c_str());
        check(worst < 3.5, fmt("12 opcoes de CDI, SOFR 1D e Term: a formula bate com o contrato simulado (pior: %.1f erros padrao)", worst));
    }
    {  // paridade, cenario a cenario
        double worst = 0.0;
        for (std::size_t path : {0u, 7u, 30u}) {
            const auto c = dump(cdi_option("t", "DI", Cap, 0.12, 2, N, 0.5), path), f = dump(cdi_option("t", "DI", Floor, 0.12, 2, N, 0.5), path);
            GenericTrade s = fixed_vs_cdi("t", "DI", 0.12, 2, N, false);
            const auto w = dump(s, path);
            for (std::size_t i = 0; i < c.mtm.size(); ++i) worst = std::max(worst, std::fabs(c.mtm[i] - f.mtm[i] - w.mtm[i]) / N);
        }
        check(worst < 1e-12, fmt("cap - floor = swap CDI x pre, em todas as datas e cenarios (%.0e do notional)", worst));
        const auto deep = dump(cdi_option("t", "DI", Cap, -0.5, 2, N, 0.5)).mtm[0], far = dump(cdi_option("t", "DI", Cap, 1.0, 2, N, 0.5)).mtm[0];
        check(deep > 0 && far >= 0.0 && far < 1.0, "strikes extremos: sem NaN, e o cap impossivel vale zero");
    }
    {  // martingal: opcao comprada de um pagamento so tem exposicao media constante e igual ao premio
        GenericConfig big = cfg;
        big.n_paths = 40000, big.intramonth = false;
        double worst = 0.0;
        for (const auto& t : {cdi_option("t", "DI", Cap, kd, 2, N, 2), sofr_option("t", "SOFR", "USDBRL", "1D", Floor, 0.036, 2, N, 2)}) {
            const GenericEngine e(m, {one({t})}, {}, big);
            const auto r = e.run();
            for (double q : r.sets[0].epe) worst = std::max(worst, std::fabs(q / e.dump_path(0).mtm[0] - 1));
            for (double q : r.sets[0].ene) worst = std::max(worst, std::fabs(q));
        }
        check(worst < 0.025, fmt("comprada: EPE = premio em todas as datas (pior: %.1f%%, ruido), e ENE = 0", 100 * worst));
    }
    std::vector<GenericTrade> all;
    for (double s : {1.0, -0.8}) {
        all.push_back(cdi_option("a", "DI", s > 0 ? Cap : Floor, kd * (1 + 0.1 * s), 2.0, s * N, 0.5));
        all.push_back(cdi_option("b", "DI", s > 0 ? Floor : Cap, kd, 1.5 + 5 / 252.0, s * N, 1.5 + 5 / 252.0));
        all.push_back(sofr_option("c", "SOFR", "USDBRL", "3M", s > 0 ? Cap : Floor, 0.037, 1.75, s * N / fx));
        all.push_back(sofr_option("d", "SOFR", "USDBRL", "1D", s > 0 ? Floor : Cap, 0.035, 2.0, s * N / fx, 0.5));
    }
    for (int kase = 0; kase < 3; ++kase) {  // sensibilidades
        auto t = all;
        if (kase == 2)
            for (auto& x : t) {
                Extinguisher r;
                r.name = "REF", r.hazard = StepCurve{{1}, {0.05, 0.08}}, r.joint = 0.4, r.recovery = 0.3, r.fx_jump = {"USDBRL", 0.3};
                x.extinguisher = r;
            }
        auto n = one(t);
        if (kase == 1) n.csa = sample::csa(sample::CsaKind::Threshold, 0.0);
        GenericConfig q = cfg;
        q.n_paths = 32, q.vega = true;
        const GenericEngine e(m, {n}, {}, q);
        const auto h = e.run(SensMode::Hybrid), f = e.run(SensMode::FullTape);
        double gap = 0.0, bump_gap = 0.0;
        auto cmp = [&](const State& a, const State& b) {
            double d = 0.0, s = 0.0;
            for (std::size_t c = 0; c < a.curve.size(); ++c)
                for (std::size_t j = 0; j < a.curve[c].size(); ++j) d = std::max(d, std::fabs(a.curve[c][j] - b.curve[c][j])), s = std::max(s, std::fabs(b.curve[c][j]));
            gap = std::max({gap, d / s, std::fabs(a.scalar[X] / b.scalar[X] - 1)});
        };
        auto cmpv = [&](const VolState& a, const VolState& b) {
            double d = 0.0, s = 0.0;
            for (std::size_t c = 0; c < a.curve.size(); ++c)
                for (std::size_t k = 0; k < a.curve[c].size(); ++k)
                    for (std::size_t j = 0; j < a.curve[c][k].size(); ++j) d = std::max(d, std::fabs(a.curve[c][k][j] - b.curve[c][k][j])), s = std::max(s, std::fabs(b.curve[c][k][j]));
            gap = std::max({gap, d / s, std::fabs(a.scalar[X] / b.scalar[X] - 1)});
        };
        cmp(h.dcva, f.dcva), cmp(h.dfva, f.dfva), cmp(h.ddva, f.ddva), cmpv(h.vcva, f.vcva), cmpv(h.vfva, f.vfva);
        for (std::size_t c : {DI, US, SO}) {
            State dir = e.zero_state();
            for (std::size_t j = 0; j < dir.curve[c].size(); ++j) dir.curve[c][j] = 1.0 + 0.3 * std::sin(double(j));
            State up = axpy(e.state(), 1e-6, dir), dn = axpy(e.state(), -1e-6, dir);
            bump_gap = std::max(bump_gap, std::fabs((e.run(SensMode::None, &up).cva - e.run(SensMode::None, &dn).cva) / 2e-6 / dot(h.dcva, dir) - 1));
        }
        VolState v = e.zero_vols();
        for (std::size_t c : {DI, US})
            for (auto& row : v.curve[c])
                for (std::size_t j = 1; j < row.size(); ++j) row[j] = 0.01 * (1 + 0.5 * std::cos(double(j)));
        bump_gap = std::max(bump_gap, std::fabs((e.with_vols(v, 1e-5).run().cva - e.with_vols(v, -1e-5).run().cva) / 2e-5 / dot(h.vcva, v) - 1));
        const char* name[3] = {"sem CSA", "com CSA", "extinguisher com salto"};
        check(gap < 1e-9 && bump_gap < 2e-4, std::string(name[kase]) + fmt(": deltas e vegas do hibrido = fita (%.0e) = motor refeito (%.0e)", gap, bump_gap));
    }
    {  // o tempo passa
        GenericMarket flat = m;
        for (std::size_t c : {DI, US})
        {
            for (double& x : flat.curves[c].f0) x = 0.05;
            for (auto& row : flat.curves[c].vol)
                for (double& v : row) v = 0.0;  // sem valor de tempo: a conta e exata
        }
        const auto parts = [&](const GenericMarket& k, const GenericTrade& t) { return GenericEngine(k, {one({t})}, {}, cfg).dump_path(0).mtm[0]; };
        const GenericTrade t0 = cdi_option("t", "DI", Cap, 0.02, 1.0, N, 0.5);  // no dinheiro ate o fim: so carrega
        const auto t1 = age(t0, 21, flat, flat);
        const double carried = parts(flat, t0) * std::exp(0.05 * 21 / 252.0), now = parts(flat, *t1);
        check(t1 && std::fabs(t1->floats[0].accrued - std::exp(0.05 / 12)) < 1e-12 && std::fabs(now / carried - 1) < 1e-9, "um mes depois: o CDI do periodo acumula, e a opcao certa de exercer so carrega juros");
        auto s0 = sofr_option("s", "SOFR", "USDBRL", "3M", Cap, 0.03, 1.0, N);
        const auto s1 = age(s0, 63, m, m);
        check(s1 && s1->floats[0].fixings[0].has_value() && !s1->floats[0].fixings[1].has_value(), "Term SOFR: a taxa do periodo que comeca vira fixing, e so ela");
        const double R = *s1->floats[0].fixings[0], al = 365.0 / 360 * 0.25;
        auto only = *s1;
        only.floats[0].pay_dates = {0.25}, only.floats[0].fixings = {R}, only.floats[0].start = 0.0;
        check(std::fabs(parts(m, only) / (N * fx * P("USD", 0.25) * std::max(R - 0.03, 0.0) * al) - 1) < 1e-10, "fixado: vale o pagamento conhecido, descontado");
        const auto rows = cash_flows(m, all);
        double pv = 0.0;
        for (const auto& r : rows) pv += r.pv;
        double v = 0.0;
        for (const auto& t : all) v += parts(m, t);
        check(std::fabs(pv - v) < 1e-6 * N && rows[0].indexer == "CDI" && rows.size() > 20, fmt("fluxos: %.0f pagamentos esperados somam o MtM", double(rows.size())));
    }
    {  // explain de um netting set com cap e floor na rodada
        sample::DailyBooks w({2}, 7);
        const GenericConfig d = sample::daily_config(100);
        Snapshot a = w.now(), b = w.next(false);
        a.market.curves.push_back(derived_curve("SOFR", "USD", std::vector<double>(a.market.curves[0].f0.size(), -0.003)));
        b.market.curves.push_back(derived_curve("SOFR", "USD", std::vector<double>(b.market.curves[0].f0.size(), -0.0032)));
        a.pfe.reset(), b.pfe.reset();
        RatedSet p = a.books[0].sets[0];
        p.set.trades.push_back(cdi_option("CAP", "DI", Cap, 0.14, 2, N, 0.5));
        p.set.trades.push_back(sofr_option("FLR", "SOFR", "USDBRL", "3M", Floor, 0.04, 1.5, N / 5));
        a.books = {Book{"CARTEIRA_1", {p}}};
        RatedSet c = p;
        c.set.trades.clear();
        for (const auto& t : p.set.trades)
            if (auto x = age(t, 1, b.market, a.market)) c.set.trades.push_back(std::move(*x));
        b.books = {Book{"CARTEIRA_1", {c}}};
        const SetRun pr = official_run(a, p, d), cr = official_run(b, c, d);
        const SetExplain x = explain_set(a, &p, &pr, b, &c, &cr, market_moves(a, b), d);
        double close = 0.0, other = 0.0;
        for (std::size_t q = 0; q < 4; ++q) {
            double s = x.previous[q] - x.current[q];
            for (const auto& r : x.rows) {
                s += r.actual[q];
                if (r.effect == Effect::Other) other = std::max(other, std::fabs(r.actual[q]));
            }
            close = std::max(close, std::fabs(s));
        }
        check(close < 1e-6 && other < 1e-6 && std::fabs(x.current[0] - x.previous[0]) > 1.0 && x.rows.size() > 4, fmt("explain: D-1 + efeitos = D (%.0e), nada em 'other' (%.0e)", close, other));
    }
    {  // PFE: simula com uma vol e apreca com a outra
        GenericMarket quiet = m;
        for (auto& c : quiet.curves)
            for (auto& r : c.vol)
                for (double& v : r) v *= 0.5;
        const auto t = cdi_option("t", "DI", Cap, kd, 2, N, 0.5);
        const auto mix = GenericEngine(simulation_market(m, real_world(m, quiet)), {one({t})}, {}, cfg).dump_path(0).mtm[0];
        const auto low = GenericEngine(quiet, {one({t})}, {}, cfg).dump_path(0).mtm[0];
        check(mix == dump(t).mtm[0] && low < 0.7 * mix, "PFE com vol historica: a opcao continua apreçada com a vol dos VAs");
    }
    {  // recusas
        auto bad = [&](std::function<void(GenericFloatLeg&)> f, const char* part) {
            auto t = cdi_option("t", "DI", Cap, 0.1, 1, N, 0.5);
            f(t.floats[0]);
            return throws([&] { dump(t); }, part);
        };
        check(bad([](auto& l) { l.principal = true; }, "sem principal") && bad([](auto& l) { l.spread = 0.01; }, "sem principal") && bad([](auto& l) { l.strike = -1.5; }, "strike") &&
                  throws([&] { sofr_option("t", "SOFR", "USDBRL", "3M", Cap, 0.04, 0.25, N); }, "maior que o tenor"), "recusa principal, spread, strike impossivel e Term de um periodo so");
    }
    {  // dentro do mes a taxa anda, e a grade nao ve. Contra o tempo continuo, com vol paralela de 1,5% ao ano: conta fechada
        GenericMarket h = market(6.0);
        auto& c = h.curves[h.curve("DI")];
        for (std::size_t k = 0; k < c.vol.size(); ++k) std::fill(c.vol[k].begin(), c.vol[k].end(), k ? 0.0 : 0.015);
        GenericConfig grid = cfg;
        grid.intramonth = false;
        auto one_period = [&](double S, double E) {
            const double F = std::exp(zero_rate(h, "DI", E) * E - (S > 0.0 ? zero_rate(h, "DI", S) * S : 0.0));
            auto t = cdi_option("t", "DI", Cap, std::pow(F, 1 / (E - S)) - 1, E, N, E - S);
            t.floats[0].start = S, t.floats[0].pay_dates = {E};
            return std::pair{t, F};
        };
        std::printf("        cap de CDI no dinheiro, premio em %% do tempo continuo, sem e com a correcao:");
        double worst = 0.0, worst_grid = 0.0;
        for (auto [S, E] : {std::pair{0.0, 1 / 12.0}, {0.0, 0.25}, {0.0, 0.5}, {0.0, 1.0}, {0.0, 2.0}, {0.0, 5.0}, {1.0, 1.5}, {4.5, 5.0}, {10 / 252.0, 137 / 252.0}, {0.0, 10 / 252.0}}) {
            const auto [t, F] = one_period(S, E);
            const double L = E - S, sd = 0.015 * std::sqrt(L * L * S + L * L * L / 3), exact = N * std::exp(-zero_rate(h, "DI", E) * E) * black(F, F, sd, 1);
            const double a = GenericEngine(h, {one({t})}, {}, grid).dump_path(0).mtm[0] / exact, b = GenericEngine(h, {one({t})}, {}, cfg).dump_path(0).mtm[0] / exact;
            std::printf(" %.2f-%.2f: %.1f e %.2f;", S, E, 100 * a, 100 * b);
            worst = std::max(worst, std::fabs(b - 1));
            const double n = 12 * E;
            if (S == 0.0 && n > 0.99) worst_grid = std::max(worst_grid, std::fabs(a - std::sqrt((n - 1) * (2 * n - 1) / (2 * n * n))));
        }
        std::printf("\n");
        check(worst < 1e-9, fmt("com a variancia do mes, o premio bate com o tempo continuo em qualquer prazo, de 10 dias a 5 anos (%.0e)", worst));
        check(worst_grid < 1e-3, "sem ela, falta raiz((n-1)(2n-1)/2n^2) num periodo de n meses: a conta do documento");
        {  // vols de verdade, com curvatura e 3 fatores: contra a soma fina feita aqui
            const std::size_t K = m.curves[DI].vol.size();
            std::vector<std::string> names;
            for (std::size_t k = 0; k < K; ++k) names.push_back(m.curves[DI].factor_name(k));
            const auto R = m.corr.submatrix(names);
            const auto& vol = m.curves[DI].vol;
            const double S = 0.5, E = 1.25;
            auto L = [&](std::size_t k, double x) {  // int_0^x vol, com vol[d] do meio de um mes ao meio do outro
                double r = 0.0;
                for (std::size_t d = 1; d < 15; ++d) {  // o trade tem 15 meses: a ultima vol e a do tenor de 14
                    const double a = d == 1 ? 0.0 : (double(d) - 0.5) / 12, b = d == 14 ? 9.0 : (double(d) + 0.5) / 12;
                    r += vol[k][d] * std::max(0.0, std::min(x, b) - a);
                }
                return r;
            };
            double var = 0.0;
            const int n = 20000;
            for (int i = 0; i < n; ++i) {
                const double u = E * (i + 0.5) / n;
                std::vector<double> a(K);
                for (std::size_t k = 0; k < K; ++k) a[k] = L(k, E - u) - L(k, std::max(0.0, S - u));
                for (std::size_t i2 = 0; i2 < K; ++i2)
                    for (std::size_t j = 0; j < K; ++j) var += E / n * a[i2] * R[i2 * K + j] * a[j];
            }
            const double F = P("DI", S) / P("DI", E), k = std::pow(F, 1 / (E - S)) - 1;
            auto t = cdi_option("t", "DI", Cap, k, E, N, E - S);
            t.floats[0].start = S, t.floats[0].pay_dates = {E};
            const double gap = std::fabs(dump(t).mtm[0] / (N * P("DI", E) * black(F, F, std::sqrt(var), 1)) - 1);
            check(gap < 1e-6, fmt("vols com curvatura e varios fatores: igual a integral feita a parte (%.0e)", gap));
            auto other = [](std::vector<GenericTrade> t) { auto n = one(std::move(t)); n.id = "OUTRO"; return n; };
            double worst_mix = 0.0;
            for (double T2 : {10 / 252.0, 0.25, 1.25}) {
                const auto x = cdi_option("t", "DI", Cap, k, T2, N, T2);
                worst_mix = std::max(worst_mix, std::fabs(GenericEngine(m, {one({x}), other({cdi_option("u", "DI", Cap, k, 3.5, N, 0.5)})}, {}, cfg).dump_path(0).mtm[0] / dump(x).mtm[0] - 1));
            }
            check(worst_mix < 1e-14, fmt("o preco nao muda com o prazo dos outros trades da carteira (%.0e)", worst_mix));
        }
        // o que a correcao nao arruma: os cenarios continuam sem andar dentro do mes, e a exposicao media cai abaixo do premio
        std::string line;
        std::printf("        EPE no fim / premio de hoje (o certo e 100%%), corrigido e sem correcao, este contra o premio certo:\n");
        double low = 1.0, longest = 0.0;
        bool closer = true;
        for (double E : {0.25, 0.5, 1.0, 2.0, 5.0}) {
            const auto [t, F] = one_period(0.0, E);
            GenericConfig big = cfg;
            big.n_paths = 40000;
            const GenericEngine e(h, {one({t})}, {}, big);
            const double p = e.dump_path(0).mtm[0];
            const auto r = e.run();
            double mean = 0.0;
            for (double q : r.sets[0].epe) mean += q / p / double(r.sets[0].epe.size());
            big.intramonth = false;
            const auto r0 = GenericEngine(h, {one({t})}, {}, big).run();
            double mean0 = 0.0;
            for (double q : r0.sets[0].epe) mean0 += q / p / double(r0.sets[0].epe.size());
            line += fmt(" %.2f: media %.1f e %.1f, fim %.1f;", E, 100 * mean, 100 * mean0, 100 * r.sets[0].epe[r.sets[0].epe.size() - 2] / p);
            low = std::min(low, mean), longest = mean;
            closer = closer && mean > mean0;
        }
        std::printf("        %s\n", line.c_str());
        check(closer, "com a correcao, a exposicao media tambem fica mais perto da certa, em todos os prazos");
        check(low > 0.75 && longest > 0.98, "o que sobra na exposicao: grande so na opcao de poucos meses");
    }
    std::printf("\n%s\n", g_failures ? (std::to_string(g_failures) + " FALHA(S)").c_str() : "TUDO OK");
    return g_failures != 0;
}
int main() try { return run(); } catch (const std::exception& e) {
    std::printf("[FALHOU] excecao: %s\n", e.what());
    return 1;
}
