#pragma once
// O "contrato" entre produtos e modelos (arquitetura inspirada em Savine,
// Modern Computational Finance: AAD and Parallel Simulations, 2018).
//
//  - O PRODUTO declara uma timeline (datas de evento) e, para cada data, um
//    SampleDef dizendo o que precisa observar ali: numerário, P(t,T), Libor...
//  - O MODELO lê isso uma vez em init(), pré-calcula tudo o que não depende
//    dos números aleatórios e, para cada caminho, preenche um Sample por data.
//  - O PRODUTO calcula o payoff a partir dos Samples, sem saber qual modelo
//    gerou os cenários.
//
// Resultado: qualquer produto roda com qualquer modelo que saiba fornecer o
// que ele pede. Swap/cap pedem Libor e descontos (Hull-White). Opções e NDF
// pedem spot e forward (GBM).

#include <cstddef>
#include <stdexcept>
#include <utility>
#include <vector>

namespace qf {

struct SampleDef {
    bool numeraire = true;                                 // numerário N(t)
    bool spot = false;                                     // S(t) do ativo
    std::vector<double> discount_mats;                     // P(t, T)
    std::vector<double> forward_mats;                      // F(t, T) do ativo
    std::vector<std::pair<double, double>> libors;         // L(t; T1, T2), simples
};

template <class T>
struct Sample {
    T numeraire{1.0};
    T spot{0.0};
    std::vector<T> discounts;
    std::vector<T> forwards;
    std::vector<T> libors;
};

template <class T>
using Scenario = std::vector<Sample<T>>;  // um Sample por data de evento

// Aloca tudo UMA vez. No loop de caminhos nada é alocado: só sobrescrito.
template <class T>
void allocate_scenario(Scenario<T>& path, const std::vector<SampleDef>& defline) {
    path.resize(defline.size());
    for (std::size_t i = 0; i < defline.size(); ++i) {
        path[i].discounts.resize(defline[i].discount_mats.size());
        path[i].forwards.resize(defline[i].forward_mats.size());
        path[i].libors.resize(defline[i].libors.size());
    }
}

// Grade de simulação = {0} U timeline. Devolve, para cada evento, o índice
// correspondente na grade. Os modelos aqui usam transições EXATAS, então não
// precisam de passos intermediários entre eventos.
inline void make_grid(const std::vector<double>& timeline, std::vector<double>& grid,
                      std::vector<std::size_t>& event_index) {
    grid.assign(1, 0.0);
    event_index.clear();
    for (double t : timeline) {
        if (t < grid.back()) throw std::invalid_argument("timeline deve ser crescente e >= 0");
        if (t > grid.back()) grid.push_back(t);
        event_index.push_back(grid.size() - 1);
    }
}

}  // namespace qf
