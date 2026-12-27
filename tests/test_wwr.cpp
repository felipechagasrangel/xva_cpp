// Testes do wrong-way risk com intensidade estocástica (docs/conceitos/hjm_multifator_vs_hull_white.md, §13).
//
//   1. Calibração: E[S(t)] = Q(t) de mercado (gaussiana: exata na grade; CIR++: até o viés do Euler).
//   2. Intensidade sem vol: o estimador com WWR = o CVA de sempre.
//   3. rho = 0: CVA com WWR = CVA independente (até o ruído).
//   4. Direção: recebe pré -> WWR com rho < 0; paga pré -> WWR com rho > 0.

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "qf/xasset/example_market.hpp"
#include "qf/xasset/wwr.hpp"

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

struct Setup {
    std::vector<double> f0;
    ForwardVols v;
    GridSwap rec, pay;
};

static Setup setup() {
    const double h = 1.0 / 12.0;
    const std::size_t M = 120;
    const Market m = example_brl_market();
    const History hist = load_history(std::string(XVA_DATA_DIR) + "/market_history.csv");
    Setup s;
    s.f0 = grid_forwards(m, 0, h, M);
    s.v = pca_forward_vols(hist, brl_layout().curves[0], h, M).all.first(3);
    double sum = 0.0;
    for (std::size_t j = 0; j < 60; ++j) sum += s.f0[j];
    const double par = std::exp(h * sum / 5.0) - 1.0;
    s.rec = grid_bullet(par, 5.0, 1e7, true, h);
    s.pay = grid_bullet(par, 5.0, 1e7, false, h);
    return s;
}

static const auto Q = [](double t) { return std::exp(-0.02 * t); };

static void test_calibration(const Setup& su) {
    std::printf("\nCalibracao: E[exp(-int lambda)] = Q(t) de mercado\n");
    const HjmMusiela m(su.f0, su.v);
    for (IntensityModel im : {IntensityModel::Gaussian, IntensityModel::CirPP}) {
        IntensitySpec is;
        is.model = im;
        is.sigma = im == IntensityModel::CirPP ? 0.08 : 0.01;
        is.rho = 0.5;
        const WwrProfile r = ns_wwr_profile(m, {su.rec}, is, 5000, 11);
        double z = 0.0, rel = 0.0;
        for (std::size_t i = 1; i < r.s.size(); ++i) {
            const double model = std::exp(r.c[i]);  // E_modelo[e^{-I}]
            z = std::max(z, std::fabs(r.s[i] - model) / r.s_se[i]);
            rel = std::max(rel, std::fabs(r.s[i] / model - 1.0));
        }
        check(z < 4.0, fmt(im == IntensityModel::Gaussian
                               ? "gaussiana: MC = esperanca exata do esquema discreto (pior |z| = %.2f, max dif %.1e)"
                               : "CIR++: MC = formula fechada do CIR (pior |z| = %.2f, max dif %.1e)",
                           z, rel));
    }
}

static void test_deterministic_limit(const Setup& su) {
    std::printf("\nSem vol de credito, o estimador com WWR e o CVA de sempre\n");
    const HjmMusiela m(su.f0, su.v);
    IntensitySpec is;
    is.model = IntensityModel::Gaussian;
    is.sigma = 1e-12;
    const WwrProfile r = ns_wwr_profile(m, {su.rec}, is, 2000, 3);
    const double a = wwr_cva(r, Q, 0.6), b = independent_cva(r, Q, 0.6);
    check(std::fabs(a / b - 1.0) < 1e-9, fmt("CVA %.2f = %.2f", a, b));
}

static void test_rho_zero_and_direction(const Setup& su) {
    std::printf("\nrho = 0 e a direcao do wrong-way risk (CIR++, 10000 caminhos)\n");
    const HjmMusiela m(su.f0, su.v);
    auto ratio = [&](const GridSwap& sw, double rho) {
        IntensitySpec is;
        is.rho = rho;
        const WwrProfile r = ns_wwr_profile(m, {sw}, is, 10000, 5);
        return wwr_cva(r, Q, 0.6) / independent_cva(r, Q, 0.6);
    };
    const double r0 = ratio(su.rec, 0.0);
    check(std::fabs(r0 - 1.0) < 0.02, fmt("rho = 0: CVA com WWR / independente = %.4f", r0));
    const double rn = ratio(su.rec, -0.8), rp = ratio(su.rec, 0.8);
    check(rn > 1.02 && rp < 0.98, fmt("recebe pre: rho -0.8 -> %.3f (WWR), rho +0.8 -> %.3f (right-way)", rn, rp));
    const double pn = ratio(su.pay, -0.8), pp = ratio(su.pay, 0.8);
    check(pp > 1.02 && pn < 0.98, fmt("paga pre: rho +0.8 -> %.3f (WWR), rho -0.8 -> %.3f (right-way)", pp, pn));
}

int main() {
    const Setup su = setup();
    test_calibration(su);
    test_deterministic_limit(su);
    test_rho_zero_and_direction(su);
    std::printf("\n%s (%d falha%s)\n", g_failures ? "FALHOU" : "TUDO OK", g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
