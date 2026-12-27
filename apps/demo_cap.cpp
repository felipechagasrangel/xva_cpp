// Cap 1y-10y trimestral em Hull-White 1F.
//
// Ao contrário do swap, o cap é uma opção: tem vega (d/d sigma) de verdade e
// depende de a. A fórmula fechada (caplet = put em zero-coupon bond) confere
// preço e sensibilidades.
//
// Uso:  demo_cap [n_caminhos]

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

    const qf::Cap cap(1.0, 10.0, 0.25, 0.045, 1'000'000.0);

    qf::McConfig cfg;
    cfg.n_paths = report::paths_from_args(argc, argv, 200'000);

    const std::size_t nz = hw.zeros.size();
    auto analytic = [&](const auto& x) {
        using T = std::decay_t<decltype(x[0])>;
        qf::ZeroCurve<T> c(hw.pillars, std::vector<T>(x.begin(), x.begin() + nz));
        return qf::cap_pv_analytic(c, x[nz], x[nz + 1], cap);
    };
    std::vector<double> g_analytic;
    const double pv_analytic = aad::gradient(analytic, hw.flatten(), g_analytic);

    const qf::McResult price_only = qf::mc_price(cap, hw, cfg);
    const qf::McResult aad = qf::mc_aad(cap, hw, cfg);
    const qf::McResult fd = qf::mc_fd(cap, hw, cfg);

    report::title("CAP 1y-10y trimestral, K = 4.50%, N = 1MM  |  Hull-White 1F");
    std::printf("  caminhos: %zu   a = %.3f   sigma = %.4f   (36 caplets)\n", cfg.n_paths, hw.a,
                hw.sigma);
    report::price("PV formula fechada", pv_analytic);
    report::price("PV Monte Carlo", aad);

    std::vector<double> scale(aad.names.size(), 1e-4);
    std::vector<std::string> unit(aad.names.size(), "por 1bp");
    report::sens_table(aad.names,
                       {{"AAD (MC)", &aad.sensitivities},
                        {"Bump (MC)", &fd.sensitivities},
                        {"AAD (fechada)", &g_analytic}},
                       scale, unit);
    std::printf("\n  -> sigma 'por 1bp' = vega para +1bp de vol normal (0.0100 -> 0.0101).\n");

    report::timings(price_only, aad, fd);
    report::tape(aad, cfg.n_paths);
    return 0;
}
