// A lição de RAM: AAD + Monte Carlo com e sem a MARCA na fita.
//
// Mesmo swap do demo_swap, em 1 thread, aumentando o número de caminhos:
//
//   Ingênua: grava TODOS os caminhos numa fita e propaga uma vez.
//            Memória cresce linearmente com N.
//   Marca:   init do modelo antes da marca, e um caminho por vez depois dela.
//            Memória constante.
//
// As duas estratégias dão exatamente as mesmas sensibilidades (a soma só muda
// de ordem). A última coluna mostra a diferença máxima entre elas.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "qf/engine.hpp"
#include "qf/models/hull_white.hpp"
#include "qf/products/rates.hpp"

int main() {
    qf::HullWhiteParams hw;
    hw.pillars = {0.5, 1, 2, 3, 5, 7, 10, 15};
    hw.zeros = {0.040, 0.041, 0.042, 0.043, 0.044, 0.045, 0.046, 0.047};
    const qf::Swap swap(0.0, 10.0, 0.5, 0.045, 1'000'000.0, true);

    std::printf("\n AAD + Monte Carlo: memoria da fita (1 thread, swap 10y semestral em HW)\n\n");
    std::printf("  %10s | %14s %9s | %14s %9s | %12s\n", "caminhos", "ingenua (MB)", "tempo",
                "marca (MB)", "tempo", "max |dif|");
    std::printf("  -----------+--------------------------+--------------------------+-------------\n");

    for (std::size_t n : {1'000u, 4'000u, 16'000u, 64'000u}) {
        qf::McConfig cfg;
        cfg.n_paths = n;
        cfg.n_threads = 1;

        cfg.strategy = qf::TapeStrategy::Naive;
        const qf::McResult naive = qf::mc_aad(swap, hw, cfg);
        cfg.strategy = qf::TapeStrategy::Mark;
        const qf::McResult mark = qf::mc_aad(swap, hw, cfg);

        double max_diff = 0.0;
        for (std::size_t i = 0; i < mark.sensitivities.size(); ++i)
            max_diff = std::max(max_diff, std::fabs(mark.sensitivities[i] - naive.sensitivities[i]));

        const double mb = 1024.0 * 1024.0;
        std::printf("  %10zu | %14.2f %8.3fs | %14.3f %8.3fs | %12.2e\n", n,
                    static_cast<double>(naive.tape_capacity_bytes) / mb, naive.seconds,
                    static_cast<double>(mark.tape_capacity_bytes) / mb, mark.seconds, max_diff);
    }

    std::printf(
        "\n  Ingenua: cresce linearmente com N (em degraus, porque o std::vector dobra a\n"
        "  capacity). 1 milhao de caminhos x 1.000 trades de um netting set de XVA nao\n"
        "  cabe em RAM nenhuma.\n"
        "  Marca: a memoria e a de 1 caminho, nao importa N. (O piso de ~2.5 MB vem da reserva\n"
        "  inicial de 65k nos que a fita faz no construtor.)\n"
        "  A marca tambem e mais rapida: a parte do init e propagada 1 vez, nao N vezes, e a\n"
        "  fita pequena cabe no cache L2/L3.\n");
    return 0;
}
