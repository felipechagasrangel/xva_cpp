// Swaps DI x Pre, DI x IPCA e DI x USD num gerador multifator correlacionado.
//
//   fatores: DI, cupom de IPCA (juro real), cupom cambial (HW 1F cada),
//            USDBRL (drift DI - cupom) e IPCA (drift DI - juro real)
//
// Parte 1: o cubo de cenarios, ou seja, a saida crua do Monte Carlo.
// Parte 2: cada swap com AAD x bump. Com inicio hoje, x formula fechada.
// Parte 3: forward-start. A convexidade aparece no preco e nas correlacoes, e
//          mesmo assim o AAD continua batendo com o bump.
// Parte 4: o lote da fita como botao de RAM.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "qf/xasset/brl_swaps.hpp"
#include "qf/xasset/engine.hpp"
#include "qf/xasset/example_market.hpp"
#include "report.hpp"

using namespace qf::xa;

struct Units {
    std::vector<double> scale;
    std::vector<std::string> unit;
    std::vector<bool> is_rho;
};

// Unidade de cada entrada, na mesma ordem de Market::flatten().
static Units units_of(const Market& m) {
    Units u;
    auto add = [&](double s, const char* n, bool rho = false) {
        u.scale.push_back(s);
        u.unit.push_back(n);
        u.is_rho.push_back(rho);
    };
    for (const auto& r : m.rates) {
        for (std::size_t i = 0; i < r.pillars.size(); ++i) add(1e-4, "por bp");
        add(1e-2, "por 0.01");
        add(1e-4, "por bp");
    }
    for (const auto& s : m.spots) {
        add(s.spot * 1e-2, "por 1%");
        add(1e-2, "por 1 vol");
        if (s.foreign < 0) add(1e-4, "por bp");
    }
    for (std::size_t i = 0; i < m.n_drivers(); ++i)
        for (std::size_t j = i + 1; j < m.n_drivers(); ++j) add(1e-2, "por 0.01", true);
    return u;
}

static void show_cube(const Market& m) {
    report::title("1. O cubo de cenarios: discount(sim, step), spot(sim, step, m)");
    const auto grid = make_xgrid({1.0, 2.0, 3.0, 5.0}, 1.0);
    const std::size_t N = 50000;
    const ScenarioCube<double> c = simulate(m, grid, 0, N, 20261128);

    std::printf("\n  %3s %5s | %10s %10s %10s %10s\n", "sim", "t", "D(0,t)", "fator CDI", "USDBRL", "IPCA idx");
    for (std::size_t s = 0; s < 2; ++s)
        for (std::size_t j = 0; j < c.n_steps(); ++j)
            std::printf("  %3zu %5.2f | %10.6f %10.6f %10.4f %10.2f\n", s, c.time(j), c.discount(s, j),
                        c.accrual(s, 0, j), c.spot(s, j, 0), c.spot(s, j, 1));

    std::printf("\n  Medias em %zu simulacoes (martingais):\n", N);
    std::printf("  %5s | %12s %12s | %14s %14s\n", "t", "E[D]", "P_DI(0,t)", "E[D S]/S0", "P_cupom(0,t)");
    for (std::size_t j = 1; j < c.n_steps(); ++j) {
        double d = 0.0, ds = 0.0;
        for (std::size_t s = 0; s < N; ++s) {
            d += c.discount(s, j);
            ds += c.discount(s, j) * c.spot(s, j, 0);
        }
        std::printf("  %5.2f | %12.6f %12.6f | %14.6f %14.6f\n", c.time(j), d / N, df0(m, 0, c.time(j)),
                    ds / N / m.spots[0].spot, df0(m, 2, c.time(j)));
    }
    std::printf("\n  Memoria deste cubo (double): %.1f MB = %zu sims x %zu passos x %zu campos x 8 B\n",
                static_cast<double>(c.bytes()) / (1024.0 * 1024.0), N, c.n_steps(),
                1 + m.n_rates() + m.n_spots());
}

template <class Swap>
static void run_swap(const char* title, const Swap& swap, const Market& m, const XConfig& cfg, double analytic,
                     bool has_analytic) {
    report::title(title);
    const auto pr = xmc_price(swap, m, cfg);
    const auto ad = xmc_aad(swap, m, cfg);
    const auto fd = xmc_fd(swap, m, cfg);
    if (has_analytic) report::price("formula fechada", analytic);
    report::price("MC (double)", pr);
    report::price("MC (AAD)", ad);

    const Units u = units_of(m);
    std::printf("\n  %-20s %-10s %14s %14s\n", "parametro", "unidade", "AAD (MC)", "bump (MC)");
    std::printf("  %-20s %-10s %14s %14s\n", "--------------------", "----------", "--------------",
                "--------------");
    for (std::size_t i = 0; i < ad.names.size(); ++i) {
        const double a = ad.sensitivities[i] * u.scale[i], f = fd.sensitivities[i] * u.scale[i];
        if (!u.is_rho[i] && std::max(std::fabs(a), std::fabs(f)) < 1.0) continue;  // esconde os ~0
        std::printf("  %-20s %-10s %14.2f %14.2f\n", ad.names[i].c_str(), u.unit[i].c_str(), a, f);
    }
    std::printf("  (linhas com |sens| < 1 BRL omitidas, exceto correlacoes)\n");
    std::printf("\n  Tempo: preco %.3f s | AAD %.3f s (%.1fx) | bump de %zu parametros %.3f s (%.1fx)\n",
                pr.seconds, ad.seconds, ad.seconds / pr.seconds, fd.sensitivities.size(), fd.seconds,
                fd.seconds / pr.seconds);
}

static void show_ram(const Market& m) {
    report::title("4. O lote da fita e o botao de RAM (1 thread, 20k simulacoes, DI x IPCA fwd)");
    const SwapDiIpca swap{1.0, 5.0, 0.0750, 1e7, 1, true};
    std::printf("\n  %8s | %12s %12s %10s | %14s\n", "lote", "pico de nos", "fita (MB)", "tempo", "dIPCA 5y/bp");
    for (std::size_t b : {1u, 16u, 256u, 4096u, 20000u}) {
        XConfig cfg;
        cfg.n_paths = 20000;
        cfg.n_threads = 1;
        cfg.aad_batch = b;
        const auto r = xmc_aad(swap, m, cfg);
        std::size_t idx = 0;
        for (; idx < r.names.size() && r.names[idx] != "IPCA 5y"; ++idx) {
        }
        std::printf("  %8zu | %12zu %12.2f %9.3fs | %14.4f\n", b, r.tape_peak_nodes,
                    static_cast<double>(r.tape_capacity_bytes) / (1024.0 * 1024.0), r.seconds,
                    r.sensitivities[idx] * 1e-4);
    }
    std::printf(
        "\n  Mesma sensibilidade em todas as linhas. Lote = 20000 e a estrategia ingenua (cubo\n"
        "  inteiro na fita). O init (curvas, drifts, Choleskys) fica antes da marca em todas.\n");
}

int main(int argc, char** argv) {
    const Market m = example_brl_market();
    XConfig cfg;
    cfg.n_paths = report::paths_from_args(argc, argv, 50000);

    show_cube(m);

    const SwapDiPre pre{0.0, 3.0, 0.1380, 1e7, true};
    const SwapDiIpca ipca{0.0, 5.0, 0.0750, 1e7, 1, true};
    const SwapDiUsd usd{0.0, 2.0, 0.0620, 1e7, 0, true};
    run_swap("2a. DI x Pre 3y: recebe 13,80% (252), paga DI, N = 10MM", pre, m, cfg, pv_analytic(pre, m), true);
    run_swap("2b. DI x IPCA 5y: recebe IPCA + 7,50%, paga DI, N = 10MM", ipca, m, cfg, pv_analytic(ipca, m),
             true);
    run_swap("2c. DI x USD 2y: recebe variacao cambial + 6,20% (lin 360), paga DI", usd, m, cfg,
             pv_analytic(usd, m), true);

    const SwapDiPre pre_f{1.0, 3.0, 0.1350, 1e7, true};
    const SwapDiIpca ipca_f{1.0, 5.0, 0.0750, 1e7, 1, true};
    const SwapDiUsd usd_f{1.0, 2.0, 0.0620, 1e7, 0, true};
    run_swap("3a. DI x Pre forward 1y-3y (sem convexidade: so curva)", pre_f, m, cfg, pv_analytic(pre_f, m), true);
    run_swap("3b. DI x IPCA forward 1y-5y (convexidade: depende de rho e sigma)", ipca_f, m, cfg, 0.0, false);
    run_swap("3c. DI x USD forward 1y-2y (convexidade: depende de rho e sigma)", usd_f, m, cfg, 0.0, false);

    show_ram(m);
    return 0;
}
