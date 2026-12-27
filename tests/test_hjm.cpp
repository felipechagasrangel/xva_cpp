// Testes do HJM gaussiano de 1 fator com drift discreto (docs/arquitetura/guia_hjm_mensal.md, §10).
//
//   1. A curva de hoje é reprecificada nos vértices.
//   2. Nível: com o drift discreto, E[1/B(t_n)] = P(0,t_n) exatamente (qualquer h, qualquer vol);
//      com o drift contínuo, o viés é O(h).
//   3. O Monte Carlo concorda com as contas exatas (é o teste que se roda num sistema sem fórmula).
//   4. Dinâmica: com a vol BondRms, a EPE do DI x Pré é a do Hull-White contínuo (exata na grade);
//      com o Euler puro (Left), o erro é O(h).

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "qf/xasset/example_market.hpp"
#include "qf/xasset/hjm.hpp"

using namespace qf::xa;

static int g_failures = 0;

static void check(bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? " OK  " : "FALHOU", what.c_str());
    if (!ok) ++g_failures;
}

static std::string fmt(const char* f, double a, double b = 0.0) {
    char buf[256];
    std::snprintf(buf, sizeof(buf), f, a, b);
    return buf;
}

static double max_abs(const std::vector<double>& v) {
    double w = 0.0;
    for (double x : v) w = std::max(w, std::fabs(x));
    return w;
}

// ---------------------------------------------------------------------------
static void test_curve() {
    std::printf("\nCurva de hoje\n");
    const Market m = example_brl_market();
    const GaussianHjm1F g(m, 0, {1.0 / 12.0, 25.0});
    double worst = 0.0;
    for (std::size_t k = 1; k <= g.n_forwards(); ++k)
        worst = std::max(worst, std::fabs(g.bond(g.start(), k) / df0(m, 0, g.time(k)) - 1.0));
    check(worst < 1e-12, fmt("P(0,t_k) dos vertices = curva DI em todos os 300 vertices (max |dif| %.1e)", worst));
    bool threw = false;
    try { (void)g.index_of(0.1); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "data fora da grade de vertices e recusada");
}

// ---------------------------------------------------------------------------
static void test_level() {
    std::printf("\nNivel: E[1/B(t_n)] / P(0,t_n) - 1 (conta exata)\n");
    const Market m = example_brl_market();
    double worst = 0.0;
    for (double h : {1.0 / 12.0, 1.0 / 52.0})
        for (HjmVol v : {HjmVol::Left, HjmVol::StepRms, HjmVol::BondRms})
            worst = std::max(worst, max_abs(GaussianHjm1F(m, 0, {h, 25.0, HjmDrift::Discrete, v}).level_bias_exact()));
    check(worst < 1e-12,
          fmt("drift discreto: zero ate 25y, passo mensal e semanal, as 3 vols (max %.1e)", worst));

    const double bm = GaussianHjm1F(m, 0, {1.0 / 12.0, 25.0, HjmDrift::Continuous}).level_bias_exact().back();
    const double bw = GaussianHjm1F(m, 0, {1.0 / 52.0, 25.0, HjmDrift::Continuous}).level_bias_exact().back();
    check(bm < -5e-4, fmt("drift continuo, mensal: vies de %.1f bp em 25y (> 5 bp)", 1e4 * bm));
    check(std::fabs(bw / bm / (12.0 / 52.0) - 1.0) < 0.10,
          fmt("vies O(h): semanal / mensal = %.3f (h_s / h_m = %.3f)", bw / bm, 12.0 / 52.0));
}

// ---------------------------------------------------------------------------
static void test_mc_level() {
    std::printf("\nMonte Carlo do nivel (5000 pares antiteticos, 25y mensal)\n");
    const Market m = example_brl_market();
    for (HjmDrift d : {HjmDrift::Discrete, HjmDrift::Continuous}) {
        const GaussianHjm1F g(m, 0, {1.0 / 12.0, 25.0, d});
        const HjmMartingale r = hjm_martingale(g, 5000, 21);
        const std::vector<double> ex = g.level_bias_exact();
        double z = 0.0;
        for (std::size_t n = 1; n < r.mean.size(); ++n)
            z = std::max(z, std::fabs((r.mean[n] / r.p0[n] - 1.0 - ex[n]) * r.p0[n] / r.se[n]));
        check(z < 4.0, fmt(d == HjmDrift::Discrete ? "discreto: MC = exato em todos os prazos (pior |z| = %.2f)"
                                                    : "continuo: MC = exato (com o vies) em todos os prazos (pior |z| = %.2f)",
                           z));
    }
}

// ---------------------------------------------------------------------------
static void test_dynamics() {
    std::printf("\nDinamica: EPE* de um DI x Pre 5y par contra o Hull-White continuo\n");
    const Market m = example_brl_market();
    SwapDiPre sw{0.0, 5.0, 0.0, 1e7, true};
    sw.fixed_rate = par_rate(sw, m);

    auto worst_err = [&](double h, HjmVol v) {
        const GaussianHjm1F g(m, 0, {h, 5.0, HjmDrift::Discrete, v});
        double w = 0.0;
        for (std::size_t i = 1; i < g.index_of(5.0); ++i)
            w = std::max(w, std::fabs(hjm_epe_pre_exact(g, sw, i) / hw_epe_pre_analytic(m, sw, g.time(i)) - 1.0));
        return w;
    };
    const double eb = worst_err(1.0 / 12.0, HjmVol::BondRms);
    check(eb < 1e-9, fmt("vol BondRms, mensal: EPE exata do modelo discreto = formula do HW (max %.1e)", eb));
    const double em = worst_err(1.0 / 12.0, HjmVol::Left), ew = worst_err(1.0 / 52.0, HjmVol::Left);
    check(em > 0.01 && em < 0.04, fmt("Euler puro (Left), mensal: erro de %.2f%% na EPE", 100 * em));
    check(ew / em < 0.35, fmt("Euler puro: erro semanal / mensal = %.2f (O(h): ~%.2f)", ew / em, 12.0 / 52.0));

    // a variância do título descontado bate com sigma^2 int_0^t B(T-u)^2 du
    const GaussianHjm1F g(m, 0, {1.0 / 12.0, 5.0, HjmDrift::Discrete, HjmVol::BondRms});
    const double a = m.rates[0].a, s = m.rates[0].sigma, T = 5.0, t = 2.0;
    const double I = (t - 2.0 * (std::exp(-a * (T - t)) - std::exp(-a * T)) / a +
                      (std::exp(-2.0 * a * (T - t)) - std::exp(-2.0 * a * T)) / (2.0 * a)) /
                     (a * a);
    const double vd = g.discounted_bond_logvar(g.index_of(t), g.index_of(T));
    check(std::fabs(vd / (s * s * I) - 1.0) < 1e-9,
          fmt("Var[ln P(2,5)/B(2)]: discreto %.8f = continuo %.8f", vd, s * s * I));

    // Monte Carlo contra a EPE exata do modelo discreto
    const HjmProfile p = hjm_epe_pre(g, sw, 5000, 33);
    double z = 0.0;
    for (std::size_t i = 1; i < p.t.size(); ++i)
        z = std::max(z, std::fabs(p.epe_disc[i] - hjm_epe_pre_exact(g, sw, i)) / p.epe_se[i]);
    check(z < 4.0, fmt("MC (5000 pares) = EPE exata em todas as 59 datas (pior |z| = %.2f)", z));
}

int main() {
    test_curve();
    test_level();
    test_mc_level();
    test_dynamics();
    std::printf("\n%s (%d falha%s)\n", g_failures ? "FALHOU" : "TUDO OK", g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
