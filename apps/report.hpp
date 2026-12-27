#pragma once
// Impressão de tabelas comuns aos demos (saída em ASCII, sem acentos, para não
// sair embaralhada no console do Windows).

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "qf/engine.hpp"

namespace report {

inline std::size_t paths_from_args(int argc, char** argv, std::size_t def) {
    return argc > 1 ? static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10)) : def;
}

inline void title(const char* t) {
    std::printf("\n==============================================================================\n");
    std::printf(" %s\n", t);
    std::printf("==============================================================================\n");
}

inline void price(const char* label, const qf::McResult& r) {
    std::printf("  %-22s %16.4f  +/- %.4f (1 desvio padrao)\n", label, r.price, r.std_error);
}

inline void price(const char* label, double v) { std::printf("  %-22s %16.4f\n", label, v); }

// Colunas de sensibilidades lado a lado. `scale` converte a unidade
// (ex.: 1e-4 = "por 1 bp").
struct Column {
    std::string name;
    const std::vector<double>* values;
};

inline void sens_table(const std::vector<std::string>& names, const std::vector<Column>& cols,
                       const std::vector<double>& scale, const std::vector<std::string>& unit) {
    std::printf("\n  %-12s %-9s", "parametro", "unidade");
    for (const auto& c : cols) std::printf(" %16s", c.name.c_str());
    std::printf("\n  %-12s %-9s", "------------", "---------");
    for (std::size_t i = 0; i < cols.size(); ++i) std::printf(" %16s", "----------------");
    std::printf("\n");
    for (std::size_t i = 0; i < names.size(); ++i) {
        std::printf("  %-12s %-9s", names[i].c_str(), unit[i].c_str());
        for (const auto& c : cols) std::printf(" %16.4f", (*c.values)[i] * scale[i]);
        std::printf("\n");
    }
}

inline void timings(const qf::McResult& price_only, const qf::McResult& aad,
                    const qf::McResult& fd) {
    std::printf("\n  Tempo (%u threads, %s)\n", aad.threads, "mesmos caminhos em todos");
    std::printf("    so preco (double)          %8.3f s\n", price_only.seconds);
    std::printf("    preco + TODAS sens (AAD)   %8.3f s   (%.1fx o preco)\n", aad.seconds,
                aad.seconds / price_only.seconds);
    std::printf("    bump & revalue (%2zu param) %8.3f s   (%.1fx o preco)\n",
                fd.sensitivities.size(), fd.seconds, fd.seconds / price_only.seconds);
}

inline void tape(const qf::McResult& aad, std::size_t n_paths) {
    const double mb = static_cast<double>(aad.tape_capacity_bytes) / (1024.0 * 1024.0);
    std::printf("\n  Fita AAD (estrategia MARCA, soma das %u threads)\n", aad.threads);
    std::printf("    nos antes da marca (init)   %10zu por thread\n", aad.tape_init_nodes);
    std::printf("    pico de nos vivos           %10zu\n", aad.tape_peak_nodes);
    std::printf("    memoria reservada           %10.2f MB\n", mb);
    const double per_path = static_cast<double>(aad.tape_peak_nodes - aad.threads * aad.tape_init_nodes) /
                            static_cast<double>(aad.threads);
    std::printf("    sem a marca seriam ~        %10.2f MB  (%zu caminhos x %.0f nos x 40 B)\n",
                per_path * static_cast<double>(n_paths) * 40.0 / (1024.0 * 1024.0), n_paths, per_path);
}

}  // namespace report
