// Swap de juros (payer 10y semestral) em Hull-White 1F.
//
// Mostra:
//   - preço do MC x fórmula fechada (o swap não depende do modelo);
//   - delta por vértice da curva: AAD no MC x AAD na fórmula x bump & revalue;
//   - sensibilidade a a e sigma (vega): ~0 no limite, pois o swap é linear em
//     bonds. No MC aparece só o ruído estatístico;
//   - custo: AAD dá todas as sensibilidades por uma fração do bump.
//
// Uso:  demo_swap [n_caminhos]

#include <vector>

#include "aad/gradient.hpp"
#include "qf/analytic.hpp"
#include "qf/engine.hpp"
#include "qf/models/hull_white.hpp"
#include "report.hpp"

int main(int argc, char** argv) {
    qf::HullWhiteParams hw;
    hw.pillars = {0.5, 1, 2, 3, 5, 7, 10, 15};
    hw.zeros = {0.040, 0.041, 0.042, 0.043, 0.044, 0.045, 0.046, 0.047};
    hw.a = 0.03;
    hw.sigma = 0.01;

    const qf::Swap swap(0.0, 10.0, 0.5, 0.045, 1'000'000.0, /*payer=*/true);

    qf::McConfig cfg;
    cfg.n_paths = report::paths_from_args(argc, argv, 200'000);

    // Fórmula fechada, diferenciada por AAD (exata)
    auto analytic = [&](const auto& x) {
        using T = std::decay_t<decltype(x[0])>;
        qf::ZeroCurve<T> c(hw.pillars, std::vector<T>(x.begin(), x.begin() + hw.zeros.size()));
        return qf::swap_pv_analytic(c, swap);
    };
    std::vector<double> g_analytic;
    const double pv_analytic = aad::gradient(analytic, hw.flatten(), g_analytic);

    const qf::McResult price_only = qf::mc_price(swap, hw, cfg);
    const qf::McResult aad = qf::mc_aad(swap, hw, cfg);
    const qf::McResult fd = qf::mc_fd(swap, hw, cfg);

    report::title("SWAP payer 10y semestral, K = 4.50%, N = 1MM  |  Hull-White 1F");
    std::printf("  caminhos: %zu   a = %.3f   sigma = %.4f   taxa par = %.4f%%\n", cfg.n_paths,
                hw.a, hw.sigma,
                100.0 * qf::par_rate(qf::ZeroCurve<double>(hw.pillars, hw.zeros), swap.schedule()));
    report::price("PV formula fechada", pv_analytic);
    report::price("PV Monte Carlo", aad);

    std::vector<double> scale(aad.names.size(), 1e-4);
    std::vector<std::string> unit(aad.names.size(), "por 1bp");
    report::sens_table(aad.names,
                       {{"AAD (MC)", &aad.sensitivities},
                        {"Bump (MC)", &fd.sensitivities},
                        {"AAD (fechada)", &g_analytic}},
                       scale, unit);

    std::printf("\n  -> AAD(MC) = Bump(MC) quase exato: a mesma derivada pathwise, sem erro de bump.\n");
    std::printf("  -> AAD(MC) ~ fechada dentro do erro de MC. a e sigma ~ 0: swap e linear em bonds.\n");

    report::timings(price_only, aad, fd);
    report::tape(aad, cfg.n_paths);
    return 0;
}
