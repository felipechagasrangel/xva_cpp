// NDF USD/BRL liquidado em USD, em GBM (S = BRL por USD).
//
//   r = juro BRL (doméstico), q = juro USD (estrangeiro).
//   Fixing em 1y, pagamento 2 dias úteis depois (~2/252).
//
// O payoff em USD é N (1 - K/S), com 1/S. Visto em BRL ele vira linear,
// N (S - K) P_f, e por isso existe fórmula fechada. O MC precisa reproduzi-la.
//
// Uso:  demo_ndf [n_caminhos]

#include <vector>

#include "aad/gradient.hpp"
#include "qf/analytic.hpp"
#include "qf/engine.hpp"
#include "qf/models/gbm.hpp"
#include "report.hpp"

int main(int argc, char** argv) {
    qf::GbmParams fx;
    fx.spot = 5.40;   // BRL por USD
    fx.rate = 0.11;   // CDI ~ 11%
    fx.div = 0.045;   // juro USD
    fx.vol = 0.15;

    const double fixing = 1.0, payment = 1.0 + 2.0 / 252.0;
    const qf::Ndf ndf(fixing, payment, /*strike=*/5.80, /*notional USD=*/1'000'000.0,
                      /*compra USD=*/true);

    qf::McConfig cfg;
    cfg.n_paths = report::paths_from_args(argc, argv, 500'000);

    auto analytic = [&](const auto& x) { return qf::ndf_pv_analytic(x[0], x[1], x[2], ndf); };
    std::vector<double> g_analytic;
    const double pv_analytic = aad::gradient(analytic, fx.flatten(), g_analytic);

    const qf::McResult price_only = qf::mc_price(ndf, fx, cfg);
    const qf::McResult aad = qf::mc_aad(ndf, fx, cfg);
    const qf::McResult fd = qf::mc_fd(ndf, fx, cfg);

    report::title("NDF compra USD 1MM, K = 5.80 BRL/USD, fixing 1y  |  GBM S0=5.40");
    std::printf("  caminhos: %zu   forward teorico = %.4f\n", cfg.n_paths,
                fx.spot * std::exp((fx.rate - fx.div) * fixing));
    report::price("PV fechada (BRL)", pv_analytic);
    report::price("PV Monte Carlo (BRL)", aad);
    report::price("PV Monte Carlo (USD)", aad.price / fx.spot);

    const std::vector<double> scale = {0.01, 1e-4, 1e-4, 0.01};
    const std::vector<std::string> unit = {"por 0.01", "por 1bp", "por 1bp", "por 1%"};
    report::sens_table(aad.names,
                       {{"AAD (MC)", &aad.sensitivities},
                        {"Bump (MC)", &fd.sensitivities},
                        {"AAD (fechada)", &g_analytic}},
                       scale, unit);
    std::printf("\n  -> vega ~ 0: o NDF e linear no spot (em BRL), nao tem opcionalidade.\n");

    report::timings(price_only, aad, fd);
    return 0;
}
