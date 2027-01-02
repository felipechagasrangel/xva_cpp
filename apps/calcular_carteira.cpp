// Lê a pasta de uma carteira, confere e calcula MtM, CVA, DVA, FVA, ColVA, MVA, EPE, ENE e PFE.
// Formato da pasta: docs/integracao/formato_da_carteira.md
//
//   calcular_carteira data/carteira_exemplo --validar             só confere os arquivos
//   calcular_carteira data/carteira_exemplo --so-mtm              confere e grava o MtM de cada trade e perna
//   calcular_carteira data/carteira_exemplo --saida out/exemplo   tudo
//     --netting-set ID   só um        --caminhos N   no lugar do que está em rodada.csv      --sensibilidades   grava também deltas e vegas
//
// Sai com 0 se calculou, 1 se a pasta tem erros, 2 se o comando está errado.
#include <chrono>
#include <cstdio>

#include "qf/xasset/book_io/report.hpp"

using namespace qf::xa::book_io;

int main(int argc, char** argv) {
    std::string folder, out, only;
    bool check = false, mtm = false, sens = false;
    double paths = 0.0;
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            auto value = [&] {
                if (i + 1 >= argc) throw std::invalid_argument("falta o valor de " + a);
                return std::string(argv[++i]);
            };
            if (a == "--validar") check = true;
            else if (a == "--so-mtm") mtm = true;
            else if (a == "--sensibilidades") sens = true;
            else if (a == "--saida") out = value();
            else if (a == "--netting-set") only = value();
            else if (a == "--caminhos") {
                paths = parse_number(value());
                if (!(paths >= 2.0) || paths > 1e7 || paths != std::floor(paths) || static_cast<long>(paths) % 2) throw std::invalid_argument("--caminhos: numero par, ate 10 milhoes");
            } else if (a[0] == '-' || !folder.empty()) throw std::invalid_argument("opcao desconhecida: " + a);
            else folder = a;
        }
        if (folder.empty()) throw std::invalid_argument("uso: calcular_carteira PASTA [--validar | --so-mtm] [--saida PASTA] [--netting-set ID] [--caminhos N] [--sensibilidades]");
        if ((check || mtm) && (sens || !only.empty())) throw std::invalid_argument("--netting-set e --sensibilidades pedem o calculo completo");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 2;
    }
    try {
        const auto t0 = std::chrono::steady_clock::now();
        if (folder.size() > 1 && (folder.back() == '/' || folder.back() == '\\')) folder.pop_back();
        if (out.empty()) out = "out/" + std::filesystem::path(folder).filename().string();
        Case c;
        std::vector<TradeValue> values;
        load_case(c, folder, &values);
        if (paths > 0.0) c.config.n_paths = static_cast<std::size_t>(paths);
        for (const Issue& i : c.issues.all()) std::printf("%s\n", str(i).c_str());
        std::printf("%s: %zu trades vivos, %zu erros, %zu avisos\n", folder.c_str(), c.trades.size(), c.issues.errors(), c.issues.warnings());
        if (c.issues.errors()) return 1;
        if (check) return 0;
        CaseResult r;
        trade_rows(c, values, r);
        if (!mtm) run_sets(c, sens, only, r, [](const std::string& id) { std::fprintf(stderr, "  %s\n", id.c_str()); });
        write_result(r, out, !mtm, sens);
        if (!mtm) {
            std::printf("\n%-14s %-14s %16s %14s %14s %14s %14s %14s\n", "nivel", "id", "mtm", "cva", "dva", "fva", "colva", "mva");
            for (std::size_t k = 0; k < r.rows.size(); ++k) {
                const auto& x = r.rows[k];
                if (x.measure != "mtm" || x.level == "trade" || x.level == "perna") continue;
                std::printf("%-14s %-14s %16.0f %14.0f %14.0f %14.0f %14.0f %14.0f\n", x.level.c_str(), x.id.c_str(), x.value, r.rows[k + 1].value, r.rows[k + 2].value, r.rows[k + 3].value, r.rows[k + 4].value, r.rows[k + 5].value);
            }
        }
        std::printf("\nGravado em %s (%.1f s)\n", out.c_str(), std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "erro: %s\n", e.what());
        return 1;
    }
}
