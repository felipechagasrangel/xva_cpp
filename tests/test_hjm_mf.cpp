// Testes do HJM multifator (Musiela, PCA) e do Hull-White multifator markoviano (docs/conceitos/hjm_multifator_vs_hull_white.md).
//
//   1. Musiela com 1 fator = GaussianHjm1F (indexado por vencimento), caminho a caminho.
//   2. Drift discreto multifator: nível exato; as regras "integral da vol" têm viés O(h).
//   3. HwMarkov (J estados) = HjmMusiela com a mesma vol, caminho a caminho.
//   4. Título por somas acumuladas = título somando as forwards.
//   5. Monte Carlo 3F = EPE exata de um DI x Pré.
//   6. PCA: os fatores reproduzem a covariância empírica; 1 fator tem correlação 1.

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "qf/xasset/example_market.hpp"
#include "qf/xasset/hjm.hpp"
#include "qf/xasset/hjm_mf.hpp"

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

static PcaResult pca(double h, std::size_t M) {
    const History hist = load_history(std::string(XVA_DATA_DIR) + "/market_history.csv");
    return pca_forward_vols(hist, brl_layout().curves[0], h, M);
}

// ---------------------------------------------------------------------------
static void test_musiela_equals_1f() {
    std::printf("\nMusiela (por tenor) = HJM 1F (por vencimento)\n");
    const Market m = example_brl_market();
    const double h = 1.0 / 12.0;
    const std::size_t M = 120;
    const GaussianHjm1F a(m, 0, {h, M * h, HjmDrift::Discrete, HjmVol::Left});
    const HjmMusiela b(grid_forwards(m, 0, h, M), ForwardVols::hull_white(m.rates[0].a, m.rates[0].sigma, h, M));
    auto pa = a.start();
    auto pb = b.start();
    const qf::PathRng rng(5);
    std::vector<double> z(60);
    rng.gaussians(0, z);
    double worst = 0.0;
    for (std::size_t i = 0; i < 60; ++i) {
        a.step(pa, z[i]);
        b.step(pb, &z[i]);
        for (std::size_t k = pa.i; k <= M; k += 7)
            worst = std::max(worst, std::fabs(b.bond(pb, k) / a.bond(pa, k) - 1.0));
        worst = std::max(worst, std::fabs(b.discount(pb) / a.discount(pa) - 1.0));
    }
    check(worst < 1e-12, fmt("mesmos z: titulos e numerario iguais em 60 passos (max %.1e)", worst));
}

// ---------------------------------------------------------------------------
static void test_drift_rules() {
    std::printf("\nNivel com 3 fatores da PCA: E[1/B(t_n)] / P(0,t_n) - 1 (exato)\n");
    const ForwardVols v = pca(1.0 / 12.0, 300).all.first(3);
    double worst = 0.0;
    for (double x : hjm_level_bias_exact(v, hjm_drift(v, DriftRule::Discrete))) worst = std::max(worst, std::fabs(x));
    check(worst < 1e-12, fmt("drift discreto: zero ate 25y (max %.1e)", worst));

    const double st = hjm_level_bias_exact(v, hjm_drift(v, DriftRule::IntegralStart)).back();
    const double en = hjm_level_bias_exact(v, hjm_drift(v, DriftRule::IntegralEnd)).back();
    check(st > 0.0 && en < 0.0,
          fmt("integral ate o inicio: %+.1f bp; ate o fim: %+.1f bp em 25y (lados opostos)", 1e4 * st, 1e4 * en));

    const ForwardVols w = pca(1.0 / 52.0, 1300).all.first(3);
    const double mm = hjm_level_bias_exact(v, hjm_drift(v, DriftRule::IntegralMid)).back();
    const double mw = hjm_level_bias_exact(w, hjm_drift(w, DriftRule::IntegralMid)).back();
    check(std::fabs(mw / mm / (12.0 / 52.0) - 1.0) < 0.15,
          fmt("integral ate o meio: semanal / mensal = %.3f (O(h): %.3f)", mw / mm, 12.0 / 52.0));
}

// ---------------------------------------------------------------------------
static void test_markov_equals_hjm() {
    std::printf("\nHull-White 3F markoviano = HJM com a mesma vol\n");
    const Market m = example_brl_market();
    const double h = 1.0 / 12.0;
    const std::size_t M = 300;
    const ExpVolFit fit = fit_exp_vols(pca(h, M).all.first(3), {0.0, 0.3, 2.0});
    const std::vector<double> f0 = grid_forwards(m, 0, h, M);
    const HjmMusiela a(f0, fit.vols(M));
    const HwMarkov b(f0, fit);
    check(b.state_size() == 3 && a.state_size() == 300, "estado: 3 numeros contra 300");
    const qf::PathRng rng(9);
    std::vector<double> z(3 * 200);
    rng.gaussians(0, z);
    auto pa = a.start();
    auto pb = b.start();
    double worst = 0.0;
    std::vector<double> cum;
    for (std::size_t i = 0; i < 200; ++i) {
        a.step(pa, &z[3 * i]);
        b.step(pb, &z[3 * i]);
        a.prefix(pa, cum);
        for (std::size_t k = pa.i; k <= M; k += 5) {
            worst = std::max(worst, std::fabs(b.bond(pb, k) / a.bond(pa, k) - 1.0));
            worst = std::max(worst, std::fabs(std::exp(-cum[k - pa.i]) / a.bond(pa, k) - 1.0));
        }
        worst = std::max(worst, std::fabs(b.discount(pb) / a.discount(pa) - 1.0));
    }
    check(worst < 1e-10, fmt("mesmos z, 200 passos: titulos, numerario e soma acumulada iguais (max %.1e)", worst));
}

// ---------------------------------------------------------------------------
static void test_mc_vs_exact() {
    std::printf("\nMonte Carlo 3F contra a EPE exata (DI x Pre 5y, 5000 caminhos)\n");
    const Market m = example_brl_market();
    const double h = 1.0 / 12.0;
    const std::size_t M = 300;
    const ForwardVols v = pca(h, M).all.first(3);
    const std::vector<double> f0 = grid_forwards(m, 0, h, M);
    double sum = 0.0;
    for (std::size_t j = 0; j < 60; ++j) sum += f0[j];
    const double par = std::pow(std::exp(h * sum), 1.0 / 5.0) - 1.0;
    const GridSwap sw = grid_bullet(par, 5.0, 1e7, true, h);
    const HjmMusiela g(f0, v);
    const NsExposure e = ns_exposure(g, {sw}, 5000, 17);
    double z = 0.0;
    for (std::size_t i = 1; i < e.t.size(); ++i)
        z = std::max(z, std::fabs(e.epe[i] - hjm_epe_bullet_exact(v, f0, sw, i)) / e.epe_se[i]);
    check(z < 4.0, fmt("EPE* em 59 datas: pior |z| = %.2f", z));
    check(std::fabs(e.epe[0]) < 1e-6 * sw.notional, "swap par: EPE*(0) = 0");
}

// ---------------------------------------------------------------------------
static void test_pca() {
    std::printf("\nPCA das forwards de DI (dados do capitulo 5)\n");
    const PcaResult p = pca(1.0 / 12.0, 300);
    double tot = 0.0;
    for (double x : p.explained) tot += x;
    check(std::fabs(tot - 1.0) < 1e-12 && p.explained[0] > p.explained[1] && p.explained[1] > p.explained[2],
          fmt("variancia explicada soma 1 e decresce (3 fatores: %.1f%%)",
              100 * (p.explained[0] + p.explained[1] + p.explained[2])));
    const ForwardVols one = p.all.first(3).one_factor_same_vols();
    check(std::fabs(one.corr(3, 119) - 1.0) < 1e-12, "1 fator: forwards de 3m e 10y com correlacao 1");
    const ForwardVols three = p.all.first(3);
    check(three.corr(3, 119) < 0.8, fmt("3 fatores: correlacao das forwards 3m x 10y = %.3f", three.corr(3, 119)));
}

int main() {
    test_musiela_equals_1f();
    test_drift_rules();
    test_markov_equals_hjm();
    test_mc_vs_exact();
    test_pca();
    std::printf("\n%s (%d falha%s)\n", g_failures ? "FALHOU" : "TUDO OK", g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
