// Testes de dados, drifts configuráveis e calibração (as duas vias).
//
//   1. Modos de drift: commodity com drift 0 (E[S] = S0), drift mu, quanto.
//   2. Vol por faixa: a variância de ln S no MC = fórmula do modelo.
//   3. Bootstrap da vol implícita com juros estocásticos: a call ATM no MC
//      bate com Black usando a vol implícita.
//   4. HW implícito: recupera (a, sigma) de cotações sintéticas.
//   5. Estimador histórico: aplicado a uma série gerada pelo próprio modelo,
//      recupera vols e correlações (é consistente).
//   6. MtM na neutra ao risco: E[D(t) V(t)] = V(0) (o MtM futuro é coerente).
//   7. Dados reais: carga, estimação e calibração das duas vias.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "qf/xasset/brl_swaps.hpp"
#include "qf/xasset/calibration.hpp"
#include "qf/xasset/data.hpp"
#include "qf/xasset/engine.hpp"
#include "qf/xasset/example_market.hpp"
#include "qf/xasset/exposure.hpp"

#ifndef XVA_DATA_DIR
#define XVA_DATA_DIR "data"
#endif

using namespace qf::xa;

static int g_failures = 0;

static void check(bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? " OK  " : "FALHOU", what.c_str());
    if (!ok) ++g_failures;
}

struct Stat {
    double mean, se;
};
static Stat stat(const std::vector<double>& x) {
    double s = 0.0, s2 = 0.0;
    for (double v : x) s += v, s2 += v * v;
    const double n = static_cast<double>(x.size());
    const double m = s / n;
    return {m, std::sqrt(std::max(0.0, s2 / n - m * m) / n)};
}
static void check_mean(const std::vector<double>& x, double target, const std::string& what) {
    const Stat s = stat(x);
    char buf[256];
    std::snprintf(buf, sizeof(buf), "%s: MC %.6g, alvo %.6g, %+.1f EP", what.c_str(), s.mean, target,
                  (s.mean - target) / s.se);
    check(std::fabs(s.mean - target) < 4.0 * s.se, buf);
}

static double black_call(double F, double K, double vol, double T, double df) {
    const double sd = vol * std::sqrt(T);
    const double d1 = (std::log(F / K) + 0.5 * sd * sd) / sd;
    return df * (F * aad::normal_cdf(d1) - K * aad::normal_cdf(d1 - sd));
}

// Acrescenta um spot ao mercado, com correlação `rho_with` com os drivers dados.
static void add_spot(Market& m, SpotFactor s, const std::vector<std::pair<std::size_t, double>>& rho_with) {
    const std::size_t d = m.n_drivers();
    for (auto& row : m.corr) row.push_back(0.0);
    m.corr.push_back(std::vector<double>(d + 1, 0.0));
    m.corr[d][d] = 1.0;
    for (const auto& [i, r] : rho_with) m.corr[i][d] = m.corr[d][i] = r;
    m.spots.push_back(std::move(s));
}

// ---------------------------------------------------------------------------
static void test_drift_modes() {
    std::printf("\nModos de drift (100k simulacoes)\n");
    const std::size_t N = 100000;
    SpotFactor oil;
    oil.name = "OIL";
    oil.spot = 70.0;
    oil.vol = 0.35;
    oil.drift = DriftMode::Constant;

    {  // medida real, mu = 0: E[S(T)] = S0
        Market m = example_brl_market();
        m.measure = Measure::RealWorld;
        add_spot(m, oil, {{3, 0.30}});
        const auto c = simulate(m, {0.0, 3.0}, 0, N, 11);
        std::vector<double> s(N);
        for (std::size_t i = 0; i < N; ++i) s[i] = c.spot(i, 1, 2);
        check_mean(s, 70.0, "commodity, medida real, drift 0: E[S(3)] = S0");
    }
    {  // medida real, mu = 8%: E[S(T)] = S0 e^{mu T}
        Market m = example_brl_market();
        m.measure = Measure::RealWorld;
        SpotFactor o = oil;
        o.mu = 0.08;
        add_spot(m, o, {{3, 0.30}});
        const auto c = simulate(m, {0.0, 3.0}, 0, N, 12);
        std::vector<double> s(N);
        for (std::size_t i = 0; i < N; ++i) s[i] = c.spot(i, 1, 2);
        check_mean(s, 70.0 * std::exp(0.24), "commodity, medida real, mu = 8%: E[S(3)] = S0 e^{0.24}");
    }
    {  // neutra ao risco BRL, cotado em USD: quanto -rho vol vol_fx
        Market m = example_brl_market();
        SpotFactor o = oil;
        o.quanto_fx = 0;
        add_spot(m, o, {{3, 0.30}});
        const auto c = simulate(m, {0.0, 3.0}, 0, N, 13);
        std::vector<double> s(N);
        for (std::size_t i = 0; i < N; ++i) s[i] = c.spot(i, 1, 2);
        check_mean(s, 70.0 * std::exp(-0.30 * 0.35 * 0.16 * 3.0),
                   "commodity em USD na medida BRL: E[S(3)] = S0 e^{-rho vol vol_fx T}");
    }
    {  // neutra ao risco: mu != 0 num ativo negociado é arbitragem
        Market m = example_brl_market();
        m.spots[0].mu = 0.05;
        bool threw = false;
        try {
            m.validate();
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "neutra ao risco com mu != 0 no cambio e rejeitado");
    }
}

static void test_term_vol() {
    std::printf("\nVol por faixa: Var[ln S(T)] no MC = formula do modelo (200k simulacoes)\n");
    Market m = example_brl_market();
    m.spots[0].vol_times = {0.5, 1.0, 2.0};
    m.spots[0].vol_term = {0.12, 0.18, 0.25};
    const std::size_t N = 200000;
    const auto c = simulate(m, {0.0, 0.75, 1.5, 3.0}, 0, N, 21);
    for (double T : {0.75, 1.5, 3.0}) {
        const std::size_t j = c.step_of(T);
        std::vector<double> x(N);
        for (std::size_t i = 0; i < N; ++i) x[i] = std::log(c.spot(i, j, 0));
        const Stat s = stat(x);
        double v = 0.0;
        for (double xi : x) v += (xi - s.mean) * (xi - s.mean);
        v /= static_cast<double>(N - 1);
        const double model = model_log_variance(m, 0, T, m.spots[0].vol_times, m.spots[0].vol_term);
        const double rel_se = std::sqrt(2.0 / static_cast<double>(N));
        char buf[200];
        std::snprintf(buf, sizeof(buf), "T = %.2f: MC %.6f, modelo %.6f (%+.1f EP)", T, v, model, (v / model - 1.0) / rel_se);
        check(std::fabs(v / model - 1.0) < 4.0 * rel_se, buf);
    }
}

static void test_bootstrap() {
    std::printf("\nBootstrap da vol implicita do cambio com juros estocasticos\n");
    Market m = example_brl_market();
    const std::vector<SpotVolQuote> q = {{"USDBRL", 0.5, 0.145}, {"USDBRL", 1.0, 0.150}, {"USDBRL", 3.0, 0.165}};
    bootstrap_spot_vol(m, 0, q);
    double worst = 0.0;
    for (const auto& x : q)
        worst = std::max(worst, std::fabs(model_log_variance(m, 0, x.expiry, m.spots[0].vol_times, m.spots[0].vol_term) -
                                          x.vol * x.vol * x.expiry));
    char buf[200];
    std::snprintf(buf, sizeof(buf), "variancia do modelo = vol_imp^2 T nos 3 vencimentos (max |dif| %.1e); vols por faixa %.4f %.4f %.4f",
                  worst, m.spots[0].vol_term[0], m.spots[0].vol_term[1], m.spots[0].vol_term[2]);
    check(worst < 1e-12, buf);

    const std::size_t N = 200000;
    const auto c = simulate(m, {0.0, 1.0, 3.0}, 0, N, 31);
    for (const auto& x : {q[1], q[2]}) {
        const double T = x.expiry;
        const std::size_t j = c.step_of(T);
        const double F = m.spots[0].spot * df0(m, 2, T) / df0(m, 0, T);
        std::vector<double> pay(N);
        for (std::size_t i = 0; i < N; ++i) pay[i] = c.discount(i, j) * std::max(c.spot(i, j, 0) - F, 0.0);
        std::snprintf(buf, sizeof(buf), "call ATM-forward %gy: MC = Black(vol implicita %.1f%%)", T, 100 * x.vol);
        check_mean(pay, black_call(F, F, x.vol, T, df0(m, 0, T)), buf);
    }
}

static void test_hw_implied() {
    std::printf("\nHW implicito: recupera (a, sigma) de cotacoes sinteticas\n");
    std::vector<RateVolQuote> q;
    for (double T : {0.5, 1.0, 2.0, 3.0, 5.0, 7.0}) q.push_back({"DI", T, 0.25, hw_normal_vol(0.20, 0.015, T, 0.25)});
    const HwFit f = calibrate_hw_implied(q);
    char buf[200];
    std::snprintf(buf, sizeof(buf), "a = %.4f (0.20), sigma = %.5f (0.015), rms %.1e", f.a, f.sigma, f.rmse);
    check(std::fabs(f.a / 0.20 - 1.0) < 0.01 && std::fabs(f.sigma / 0.015 - 1.0) < 0.01, buf);
    const HwFit g = calibrate_hw_implied(q, 0.20);
    std::snprintf(buf, sizeof(buf), "com a fixo = 0.20: sigma = %.5f", g.sigma);
    check(std::fabs(g.sigma / 0.015 - 1.0) < 1e-9, buf);
}

// Série sintética mensal gerada pelo próprio modelo, no formato do CSV real.
static History synthetic_history(const Market& m, const Layout& L, int years, std::uint64_t seed) {
    std::vector<std::string> dates;
    std::vector<double> t;
    const long d0 = days_from_civil(1980, 1, 1);
    for (int i = 0; i <= 12 * years; ++i) {
        const int y = 1980 + i / 12, mo = 1 + i % 12;
        char b[16];
        std::snprintf(b, sizeof(b), "%04d-%02d-01", y, mo);
        dates.push_back(b);
        t.push_back(static_cast<double>(days_from_civil(y, mo, 1) - d0) / 365.25);
    }
    const auto c = simulate(m, t, 0, 1, seed);
    History h;
    h.dates = dates;
    for (const auto& cc : L.curves)
        for (double T : cc.pillars) h.columns.push_back(cc.column(T));
    for (const auto& s : L.spots) h.columns.push_back(s.column);
    for (std::size_t j = 0; j < t.size(); ++j) {
        std::vector<double> row;
        for (std::size_t k = 0; k < L.curves.size(); ++k)
            for (double T : L.curves[k].pillars) {
                const double z = -std::log(c.bond(0, j, k, t[j] + T)) / T;
                row.push_back(L.curves[k].comp == Compounding::Exp252 ? std::exp(z) - 1.0
                                                                       : (std::exp(z * T) - 1.0) * 360.0 / (365.0 * T));
            }
        for (std::size_t s = 0; s < L.spots.size(); ++s) row.push_back(c.spot(0, j, s));
        h.rows.push_back(row);
    }
    return h;
}

static void test_historical_consistency() {
    std::printf("\nEstimador historico em serie sintetica (40 anos mensais, parametros conhecidos)\n");
    Market m = example_brl_market();
    m.measure = Measure::RealWorld;
    const Layout L = brl_layout();
    const History h = synthetic_history(m, L, 40, 2024);
    const HistoricalEstimate e = estimate_historical(h, L);
    char buf[256];
    for (std::size_t k = 0; k < 3; ++k) {
        std::snprintf(buf, sizeof(buf), "%s: a %.3f (%.3f), sigma %.4f (%.4f)", e.curves[k].name.c_str(), e.curves[k].a,
                      m.rates[k].a, e.curves[k].sigma, m.rates[k].sigma);
        check(std::fabs(e.curves[k].a / m.rates[k].a - 1.0) < 0.05 &&
                  std::fabs(e.curves[k].sigma / m.rates[k].sigma - 1.0) < 0.15,
              buf);
    }
    for (std::size_t s = 0; s < 2; ++s) {
        std::snprintf(buf, sizeof(buf), "%s: vol %.4f (%.4f)", e.spots[s].name.c_str(), e.spots[s].vol, m.spots[s].vol);
        check(std::fabs(e.spots[s].vol / m.spots[s].vol - 1.0) < 0.15, buf);
    }
    double worst = 0.0;
    for (std::size_t i = 0; i < 5; ++i)
        for (std::size_t j = i + 1; j < 5; ++j) worst = std::max(worst, std::fabs(e.corr[i][j] - m.corr[i][j]));
    std::snprintf(buf, sizeof(buf), "correlacoes: max |estimada - verdadeira| = %.3f (480 obs, EP ~ 0.045)", worst);
    check(worst < 0.18, buf);
}

static void test_mtm_martingale() {
    std::printf("\nMtM futuro coerente: E[D(t) V(t)] = V(0) na neutra ao risco (100k simulacoes)\n");
    const Market m = example_brl_market();
    const Pricer p(m);
    const std::size_t N = 100000;
    auto run = [&](const char* name, const auto& sw, double t) {
        const auto c = simulate(m, product_grid({t, sw.maturity}, m, 0.0), 0, N, 41);
        const std::size_t j = c.step_of(t);
        std::vector<double> dv(N);
        for (std::size_t i = 0; i < N; ++i) dv[i] = c.discount(i, j) * sw.mtm(c, i, j, p);
        check_mean(dv, pv_analytic(sw, m), std::string(name) + " em t = " + std::to_string(t).substr(0, 4));
    };
    run("DI x Pre 3y", SwapDiPre{0.0, 3.0, 0.1380, 1e7, true}, 1.5);
    run("DI x Pre fwd 1y-3y, antes do inicio", SwapDiPre{1.0, 3.0, 0.1350, 1e7, true}, 0.5);
    run("DI x IPCA 5y", SwapDiIpca{0.0, 5.0, 0.0750, 1e7, 1, true}, 2.0);
    run("DI x USD 2y", SwapDiUsd{0.0, 2.0, 0.0620, 1e7, 0, true}, 1.0);

    // Pricer com outros a/sigma: o mapeamento pela taxa curta preserva r(t)
    Market other = m;
    other.rates[0].a = 0.30;
    other.rates[0].sigma = 0.025;
    const Pricer po(other);
    const auto c = simulate(m, {0.0, 2.0}, 0, 1000, 42);
    double worst = 0.0;
    for (std::size_t i = 0; i < 1000; ++i) {
        // bond de prazo curtíssimo revela a taxa curta: -ln P(t, t+h)/h -> r - f(0,t) + ...
        const double h = 1e-6;
        const double y_o = -std::log(po.bond(c, i, 1, 0, 2.0 + h)) / h;
        const double y_s = -std::log(c.bond(i, 1, 0, 2.0 + h)) / h;
        worst = std::max(worst, std::fabs(y_o - y_s));
    }
    char buf[160];
    std::snprintf(buf, sizeof(buf), "Pricer com outro (a, sigma): mesma taxa curta no cenario (max |dif| %.1e)", worst);
    check(worst < 1e-6, buf);
}

static void test_real_data() {
    std::printf("\nDados reais (data/market_history.csv)\n");
    const std::string dir = XVA_DATA_DIR;
    const History h = load_history(dir + "/market_history.csv");
    const Layout L = brl_layout();
    char buf[256];
    std::snprintf(buf, sizeof(buf), "%zu datas, de %s a %s", h.size(), h.dates.front().c_str(), h.dates.back().c_str());
    check(h.size() >= 24, buf);

    const ImpliedQuotes q = load_implied_quotes(dir + "/implied_vols_ilustrativo.csv");
    const TwoWayCalibration cal = calibrate_two_ways(h, L, q);
    check(true, "calibracao das duas vias sem erro (Cholesky das correlacoes historicas OK, shrinkage " +
                    std::to_string(cal.hist.shrinkage).substr(0, 4) + ")");
    const double v = cal.hist.spots[0].vol;
    std::snprintf(buf, sizeof(buf), "vol historica do USDBRL %.1f%% (faixa plausivel 5%%-40%%)", 100 * v);
    check(v > 0.05 && v < 0.40, buf);

    const SwapDiUsd usd{0.0, 2.0, par_rate(SwapDiUsd{0.0, 2.0, 0.0, 1e7, 0, true}, cal.xva), 1e7, 0, true};
    XConfig cfg;
    cfg.n_paths = 100000;
    const auto r = xmc_price(usd, cal.xva, cfg);
    std::snprintf(buf, sizeof(buf), "DI x USD 2y par no mercado de %s: MC %.0f +/- %.0f (alvo 0)", h.dates.back().c_str(),
                  r.price, r.std_error);
    check(std::fabs(r.price) < 4.0 * r.std_error, buf);
}

int main() {
    test_drift_modes();
    test_term_vol();
    test_bootstrap();
    test_hw_implied();
    test_historical_consistency();
    test_mtm_martingale();
    test_real_data();
    std::printf("\n%s (%d falha%s)\n", g_failures ? "FALHOU" : "TUDO OK", g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
