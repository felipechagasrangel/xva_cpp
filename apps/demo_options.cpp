// Opções sobre ação em GBM: europeia (confere com Black-Scholes) e asiática
// aritmética (sem fórmula fechada: confere com bump & revalue).
//
// Gregas por AAD: delta (S0), rho (r), sensibilidade ao dividendo (q), vega (sigma).
//
// Uso:  demo_options [n_caminhos]

#include <vector>

#include "aad/gradient.hpp"
#include "qf/analytic.hpp"
#include "qf/engine.hpp"
#include "qf/models/gbm.hpp"
#include "report.hpp"

int main(int argc, char** argv) {
    qf::GbmParams gbm;
    gbm.spot = 100.0;
    gbm.rate = 0.05;
    gbm.div = 0.02;
    gbm.vol = 0.20;

    qf::McConfig cfg;
    cfg.n_paths = report::paths_from_args(argc, argv, 500'000);

    // Escalas: delta por 1.00 de spot; rho, q e vega por 1% (0.01)
    const std::vector<double> scale = {1.0, 0.01, 0.01, 0.01};
    const std::vector<std::string> unit = {"por 1.00", "por 1%", "por 1%", "por 1%"};

    // ---------------- Europeia ----------------
    const qf::EuropeanOption call(1.0, 100.0, /*call=*/true);
    auto bs = [&](const auto& x) {
        return qf::black_scholes(x[0], x[1], x[2], x[3], call.strike(), call.maturity(), true);
    };
    std::vector<double> g_bs;
    const double pv_bs = aad::gradient(bs, gbm.flatten(), g_bs);

    const qf::McResult e_price = qf::mc_price(call, gbm, cfg);
    const qf::McResult e_aad = qf::mc_aad(call, gbm, cfg);
    const qf::McResult e_fd = qf::mc_fd(call, gbm, cfg);

    report::title("CALL europeia  K = 100, T = 1y  |  GBM S0=100 r=5% q=2% vol=20%");
    std::printf("  caminhos: %zu\n", cfg.n_paths);
    report::price("PV Black-Scholes", pv_bs);
    report::price("PV Monte Carlo", e_aad);
    report::sens_table(e_aad.names,
                       {{"AAD (MC)", &e_aad.sensitivities},
                        {"Bump (MC)", &e_fd.sensitivities},
                        {"AAD (BS)", &g_bs}},
                       scale, unit);
    report::timings(e_price, e_aad, e_fd);

    // ---------------- Asiática ----------------
    const qf::AsianOption asian(1.0, 12, 100.0, /*call=*/true);
    const qf::McResult a_price = qf::mc_price(asian, gbm, cfg);
    const qf::McResult a_aad = qf::mc_aad(asian, gbm, cfg);
    const qf::McResult a_fd = qf::mc_fd(asian, gbm, cfg);

    report::title("CALL asiatica aritmetica  12 fixings mensais, K = 100, T = 1y  |  GBM");
    report::price("PV Monte Carlo", a_aad);
    report::sens_table(a_aad.names,
                       {{"AAD (MC)", &a_aad.sensitivities}, {"Bump (MC)", &a_fd.sensitivities}},
                       scale, unit);
    std::printf("\n  -> Sem formula fechada: o bump e a unica conferencia, e o AAD bate com ele.\n");
    report::timings(a_price, a_aad, a_fd);
    report::tape(a_aad, cfg.n_paths);
    return 0;
}
