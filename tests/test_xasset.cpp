// Testes do gerador multifator BRL (qf/xasset).
//
//   1. Cholesky: L L^T = A, e o AAD através dela bate com diferenças finitas.
//   2. Martingais: E[D(T)] = P_DI(0,T), E[D(T) S(T)] = S0 P_cupom(0,T),
//      E[D(T) I(T)] = I0 P_real(0,T) e E[D(t) S(t) P_f(t,T)] = S0 P_f(0,T).
//      É isso que prova que o drift r_dom - r_for e o ajuste quanto estão
//      certos. Sem o ajuste quanto o forward de câmbio sai viesado, e o teste
//      confere que o viés é detectado.
//   3. Swaps DI x Pré / IPCA / USD com início hoje: MC = fórmula fechada.
//   4. AAD = bump com os mesmos números aleatórios (inclusive forward-start,
//      onde há convexidade e sensibilidade às correlações).
//   5. Resultado independente do lote da fita e do número de threads, e
//      memória da fita linear no tamanho do lote.

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "aad/gradient.hpp"
#include "qf/xasset/brl_swaps.hpp"
#include "qf/xasset/engine.hpp"
#include "qf/xasset/example_market.hpp"

using namespace qf::xa;

static int g_failures = 0;

static void check(bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? " OK  " : "FALHOU", what.c_str());
    if (!ok) ++g_failures;
}

static void check_vectors(const std::vector<double>& a, const std::vector<double>& b, double rel,
                          double abs_floor, const std::string& what) {
    bool ok = a.size() == b.size();
    double worst = 0.0;
    std::size_t iw = 0;
    for (std::size_t i = 0; ok && i < a.size(); ++i) {
        const double d = std::fabs(a[i] - b[i]);
        if (d > rel * std::fabs(b[i]) + abs_floor) ok = false;
        if (d > worst) worst = d, iw = i;
    }
    char buf[96];
    std::snprintf(buf, sizeof(buf), " (max |dif| = %.3e no item %zu)", worst, iw);
    check(ok, what + buf);
}

// Média e erro padrão de uma amostra, conferindo |média - alvo| < 4 EP.
static void check_mean(const std::vector<double>& x, double target, const char* what, bool expect = true) {
    double s = 0.0, s2 = 0.0;
    for (double v : x) s += v, s2 += v * v;
    const double n = static_cast<double>(x.size());
    const double m = s / n;
    const double se = std::sqrt(std::max(0.0, s2 / n - m * m) / n);
    const double z = (m - target) / se;
    char buf[200];
    std::snprintf(buf, sizeof(buf), "%s: MC %.6f, alvo %.6f, %+.1f EP", what, m, target, z);
    check(expect ? std::fabs(z) < 4.0 : std::fabs(z) > 4.0, buf);
}

// ---------------------------------------------------------------------------
static void test_cholesky() {
    std::printf("\nCholesky\n");
    const std::size_t n = 4;
    const std::vector<double> A = {4.0, 1.2, 0.4, -0.6, 1.2, 3.0, 0.5, 0.2,
                                   0.4, 0.5, 2.0, 0.3, -0.6, 0.2, 0.3, 1.5};
    const auto L = cholesky(A, n);
    double worst = 0.0;
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = 0; j < n; ++j) {
            double s = 0.0;
            for (std::size_t k = 0; k < n; ++k) s += L[i * n + k] * L[j * n + k];
            worst = std::max(worst, std::fabs(s - A[i * n + j]));
        }
    check(worst < 1e-14, "L L^T = A");

    auto f = [n](const auto& a) {
        auto l = cholesky(a, n);
        auto s = l[0];
        for (std::size_t i = 1; i < l.size(); ++i) s = s + l[i] * static_cast<double>(i + 1);
        return s;
    };
    std::vector<double> g;
    aad::gradient(f, A, g);
    check_vectors(g, aad::fd_gradient(f, A), 1e-6, 1e-8, "AAD atraves da Cholesky = diferencas finitas");

    bool threw = false;
    try {
        cholesky(std::vector<double>{1.0, 2.0, 2.0, 1.0}, 2);
    } catch (const std::domain_error&) {
        threw = true;
    }
    check(threw, "matriz nao positiva definida gera erro");
}

// Mercado "estressado": vols e correlações grandes para o ajuste quanto pesar.
static Market stress_market() {
    Market m = example_brl_market();
    m.rates[2].sigma = 0.015;
    m.spots[0].vol = 0.25;
    m.spots[1].vol = 0.05;
    m.corr[2][3] = m.corr[3][2] = -0.50;  // cupom cambial x USDBRL
    m.corr[1][4] = m.corr[4][1] = -0.50;  // juro real x IPCA
    return m;
}

static void test_martingales() {
    std::printf("\nMartingais do gerador (mercado estressado, 100k simulacoes)\n");
    for (bool quanto : {true, false}) {
        Market m = stress_market();
        m.quanto_drift = quanto;
        const auto grid = make_xgrid({3.0, 5.0}, 0.5);
        const std::size_t N = 100000;
        const ScenarioCube<double> c = simulate(m, grid, 0, N, 777);
        const std::size_t s3 = c.step_of(3.0), s5 = c.step_of(5.0);
        const double S0 = m.spots[0].spot, I0 = m.spots[1].spot;

        std::vector<double> d(N), fx(N), ipca(N), fxbond(N), dibond(N);
        for (std::size_t i = 0; i < N; ++i) {
            d[i] = c.discount(i, s5);
            fx[i] = c.discount(i, s5) * c.spot(i, s5, 0) / S0;
            ipca[i] = c.discount(i, s5) * c.spot(i, s5, 1) / I0;
            fxbond[i] = c.discount(i, s3) * c.spot(i, s3, 0) * c.bond(i, s3, 2, 5.0) / S0;
            dibond[i] = c.discount(i, s3) * c.bond(i, s3, 0, 5.0);
        }
        if (quanto) {
            check_mean(d, df0(m, 0, 5.0), "E[D(5)]            = P_DI(0,5)");
            check_mean(dibond, df0(m, 0, 5.0), "E[D(3) P_DI(3,5)]  = P_DI(0,5)");
            check_mean(fx, df0(m, 2, 5.0), "E[D(5) S(5)]/S0    = P_cupom(0,5)");
            check_mean(fxbond, df0(m, 2, 5.0), "E[D(3) S(3) P_cupom(3,5)]/S0 = P_cupom(0,5)");
            check_mean(ipca, df0(m, 1, 5.0), "E[D(5) I(5)]/I0    = P_real(0,5)");
        } else {
            check_mean(fx, df0(m, 2, 5.0), "SEM ajuste quanto, E[D(5) S(5)]/S0 fica viesado (|z| > 4)", false);
        }
    }
}

static void test_swaps_closed_form() {
    std::printf("\nSwaps com inicio hoje: MC x formula fechada (200k simulacoes)\n");
    const Market m = example_brl_market();
    XConfig cfg;
    cfg.n_paths = 200000;
    auto run = [&](const char* name, const auto& swap) {
        const auto r = xmc_price(swap, m, cfg);
        const double pv = pv_analytic(swap, m);
        char buf[200];
        std::snprintf(buf, sizeof(buf), "%s: MC %.0f +/- %.0f, fechada %.0f", name, r.price, r.std_error, pv);
        check(std::fabs(r.price - pv) < 4.0 * r.std_error, buf);
    };
    run("DI x Pre  3y", SwapDiPre{0.0, 3.0, 0.1380, 1e7, true});
    run("DI x Pre  fwd 1y-3y", SwapDiPre{1.0, 3.0, 0.1350, 1e7, true});
    run("DI x IPCA 5y", SwapDiIpca{0.0, 5.0, 0.0750, 1e7, 1, true});
    run("DI x USD  2y", SwapDiUsd{0.0, 2.0, 0.0620, 1e7, 0, true});
}

static void test_aad_vs_fd() {
    std::printf("\nAAD = bump (mesmos numeros aleatorios, 2k simulacoes)\n");
    const Market m = example_brl_market();
    XConfig cfg;
    cfg.n_paths = 2000;
    auto run = [&](const char* name, const auto& swap) {
        const auto pr = xmc_price(swap, m, cfg);
        const auto ad = xmc_aad(swap, m, cfg);
        const auto fd = xmc_fd(swap, m, cfg);
        check(std::fabs(ad.price - pr.price) < 1e-9 * (1.0 + std::fabs(pr.price)),
              std::string(name) + ": preco AAD = preco double");
        check_vectors(ad.sensitivities, fd.sensitivities, 1e-5, 1e-6 * swap.notional,
                      std::string(name) + ": AAD = bump nos " + std::to_string(ad.names.size()) + " parametros");
    };
    run("DI x Pre  fwd 1y-3y", SwapDiPre{1.0, 3.0, 0.1350, 1e7, true});
    run("DI x IPCA fwd 1y-5y", SwapDiIpca{1.0, 5.0, 0.0750, 1e7, 1, true});
    run("DI x USD  fwd 1y-2y", SwapDiUsd{1.0, 2.0, 0.0620, 1e7, 0, true});
    run("DI x USD  2y", SwapDiUsd{0.0, 2.0, 0.0620, 1e7, 0, true});
}

static void test_batch_invariance() {
    std::printf("\nLote da fita e threads nao mudam o resultado\n");
    const Market m = example_brl_market();
    const SwapDiIpca swap{1.0, 5.0, 0.0750, 1e7, 1, true};
    XConfig cfg;
    cfg.n_paths = 3000;
    cfg.n_threads = 1;
    cfg.aad_batch = 1;
    const auto b1 = xmc_aad(swap, m, cfg);
    cfg.aad_batch = 3000;
    const auto bN = xmc_aad(swap, m, cfg);
    cfg.aad_batch = 37;
    cfg.n_threads = 5;
    const auto b37 = xmc_aad(swap, m, cfg);

    check_vectors(bN.sensitivities, b1.sensitivities, 1e-9, 1e-6, "lote 3000 = lote 1");
    check_vectors(b37.sensitivities, b1.sensitivities, 1e-9, 1e-6, "lote 37 com 5 threads = lote 1 com 1 thread");

    const double per_path_1 = static_cast<double>(b1.tape_peak_nodes - b1.tape_init_nodes);
    const double per_path_N = static_cast<double>(bN.tape_peak_nodes - bN.tape_init_nodes) / 3000.0;
    char buf[200];
    std::snprintf(buf, sizeof(buf), "fita linear no lote: %.0f nos/caminho (lote 1) vs %.0f (lote 3000); init %zu nos",
                  per_path_1, per_path_N, b1.tape_init_nodes);
    check(std::fabs(per_path_N - per_path_1) < 0.01 * per_path_1, buf);
}

int main() {
    test_cholesky();
    test_martingales();
    test_swaps_closed_form();
    test_aad_vs_fd();
    test_batch_invariance();
    std::printf("\n%s (%d falha%s)\n", g_failures ? "FALHOU" : "TUDO OK", g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
