// Lê a pasta de uma carteira, confere e calcula MtM, CVA, DVA, FVA, ColVA, MVA, EPE, ENE e PFE.
// Formato da pasta: docs/integracao/formato_da_carteira.md
//
//   calcular_carteira data/carteira_exemplo --validar             só confere os arquivos
//   calcular_carteira data/carteira_exemplo --so-mtm              confere e grava o MtM de cada trade e perna
//   calcular_carteira data/carteira_exemplo --saida out/exemplo   tudo
//     --netting-set A,B   só estes     --caminhos N   no lugar do que está em rodada.csv      --sensibilidades   grava também deltas e vegas
//     --planejar N        mostra como dividir os netting sets em N jobs      --job K/N   calcula o K-ésimo deles
//     --um-por-vez        um Monte Carlo por netting set, para conferir a rodada conjunta
//     --perfil-diario     um PFE por dia útil      --por-cenario   grava os cenários, para juntar vários jobs com agrupar_carteira
//
// Sai com 0 se calculou, 1 se a pasta tem erros, 2 se o comando está errado.
#include <chrono>
#include <cstdio>
#include <sstream>

#include "qf/xasset/book_io/report.hpp"

using namespace qf::xa::book_io;

int main(int argc, char** argv) {
    std::string folder, out;
    RunOptions run;
    bool check = false, mtm = false, daily = false, scenarios = false;
    double paths = 0.0;
    std::size_t job = 0, jobs = 0;  // --planejar N: so jobs; --job K/N: os dois
    auto count = [](const std::string& s, const std::string& what) {
        const double x = parse_number(s);
        if (!(x >= 1.0) || x > 100000.0 || x != std::floor(x)) throw std::invalid_argument(what + ": numero inteiro, a partir de 1");
        return static_cast<std::size_t>(x);
    };
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            auto value = [&] {
                if (i + 1 >= argc) throw std::invalid_argument("falta o valor de " + a);
                return std::string(argv[++i]);
            };
            if (a == "--validar") check = true;
            else if (a == "--so-mtm") mtm = true;
            else if (a == "--sensibilidades") run.sensitivities = true;
            else if (a == "--perfil-diario") daily = true;
            else if (a == "--por-cenario") scenarios = true;
            else if (a == "--saida") out = value();
            else if (a == "--um-por-vez") run.share = false;
            else if (a == "--planejar") jobs = count(value(), a);
            else if (a == "--job") {
                const std::string v = value();
                const auto bar = v.find('/');
                if (bar == std::string::npos) throw std::invalid_argument("--job: use K/N, como 1/4");
                job = count(v.substr(0, bar), a), jobs = count(v.substr(bar + 1), a);
                if (job > jobs) throw std::invalid_argument("--job " + v + ": o numero do job passa do total");
            }
            else if (a == "--netting-set") {
                std::stringstream ids(value());
                for (std::string id; std::getline(ids, id, ',');) run.only.push_back(id);
                if (run.only.empty()) throw std::invalid_argument("--netting-set: falta o nome");
            }
            else if (a == "--caminhos") {
                paths = parse_number(value());
                if (!(paths >= 2.0) || paths > 1e7 || paths != std::floor(paths) || static_cast<long>(paths) % 2) throw std::invalid_argument("--caminhos: numero par, ate 10 milhoes");
            } else if (a[0] == '-' || !folder.empty()) throw std::invalid_argument("opcao desconhecida: " + a);
            else folder = a;
        }
        if (folder.empty()) throw std::invalid_argument("uso: calcular_carteira PASTA [--validar | --so-mtm] [--saida PASTA] [--netting-set A,B | --planejar N | --job K/N] [--um-por-vez] [--caminhos N] [--sensibilidades] [--perfil-diario] [--por-cenario]");
        if ((check || mtm) && (run.sensitivities || !run.only.empty() || daily || scenarios)) throw std::invalid_argument("--netting-set, --sensibilidades, --perfil-diario e --por-cenario pedem o calculo completo");
        if (jobs && (check || mtm || !run.only.empty())) throw std::invalid_argument("--planejar e --job nao se juntam a --netting-set, --validar e --so-mtm");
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
        if (jobs) {
            const auto cost = book_costs(c.data, run.share, run.sensitivities);
            const Plan plan = split_jobs(cost, jobs);
            if (!job) {
                double all = 0.0;
                for (const auto& l : plan.load) all += l.cost;
                for (std::size_t j = 0; j < jobs; ++j) {
                    std::printf("job %zu/%zu %6.1f%%  ", j + 1, jobs, 100.0 * plan.load[j].cost / all);
                    bool first = true;
                    for (std::size_t k = 0; k < cost.size(); ++k)
                        if (plan.job[k] == j) std::printf("%s%s", first ? "" : ",", cost[k].id.c_str()), first = false;
                    std::printf("%s\n", first ? "(vazio)" : "");
                }
                return 0;
            }
            for (std::size_t k = 0; k < cost.size(); ++k)
                if (plan.job[k] + 1 == job) run.only.push_back(cost[k].id);
            run.none = run.only.empty();
        }
        CaseResult r;
        trade_rows(c, values, r);
        clear_job(out);
        if (scenarios) run.scenarios = out;
        JobIndex index;
        if (!mtm) index = run_sets(c, run, r, [](const std::string& id) { std::fprintf(stderr, "  %s\n", id.c_str()); });
        write_result(r, out, {!mtm, daily});
        if (run.sensitivities) write_sensitivities(r, out);
        else clear_sensitivities(out);
        if (scenarios) {  // por último: o índice diz que o job terminou
            const auto& g = c.config;
            index.lot = {{"programa", __DATE__ " " __TIME__}, {"pasta", folder_hash(folder)}, {"data", iso(c.today)}, {"semente", std::to_string(g.seed)}, {"cenarios", std::to_string(g.n_paths)},
                         {"antitetico", g.antithetic ? "sim" : "nao"}, {"quantil_pfe", full(g.pfe_quantile)}, {"sensibilidades", run.sensitivities ? "sim" : "nao"}};
            save_index(out, index);
        }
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
