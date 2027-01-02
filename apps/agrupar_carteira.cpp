// Junta os jobs de uma carteira distribuída e grava os mesmos arquivos da rodada única (docs/integracao/distribuir.md)
//
//   calcular_carteira PASTA --netting-set A,B --por-cenario --saida out/job1
//   calcular_carteira PASTA --netting-set C   --por-cenario --saida out/job2
//   agrupar_carteira out/job1 out/job2 --saida out/total [--perfil-diario]
//
// Sai com 0 se juntou, 1 se falta, repete ou não combina algum job, 2 se o comando está errado.
#include <cstdio>

#include "qf/xasset/book_io/jobs.hpp"

using namespace qf::xa::book_io;

int main(int argc, char** argv) {
    std::vector<std::string> jobs;
    std::string out;
    bool daily = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--saida" && i + 1 < argc) out = argv[++i];
        else if (a == "--perfil-diario") daily = true;
        else if (!a.empty() && a[0] != '-') jobs.push_back(a);
        else return std::fprintf(stderr, "opcao desconhecida, ou sem valor: %s\n", a.c_str()), 2;
    }
    if (jobs.empty() || out.empty()) return std::fprintf(stderr, "uso: agrupar_carteira JOB1 JOB2 ... --saida PASTA [--perfil-diario]\n"), 2;
    try {
        for (const auto& j : jobs)
            if (std::filesystem::weakly_canonical(j) == std::filesystem::weakly_canonical(out)) throw std::invalid_argument("--saida nao pode ser a pasta de um job");
        const CaseResult r = merge_jobs(jobs);
        write_result(r, out, {true, daily});
        if (r.sens.empty()) clear_sensitivities(out);
        else write_sensitivities(r, out);
        std::size_t n = 0;
        double peak = 0.0;
        for (const auto& x : r.rows) n += x.level == "netting_set" && x.measure == "mtm";
        for (const auto& x : r.profiles)
            if (x.level == "total" && x.measure == "pfe") peak = std::max(peak, x.value);
        std::printf("%zu jobs, %zu netting sets, pico do PFE total %.0f\nGravado em %s\n", jobs.size(), n, peak, out.c_str());
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "erro: %s\n", e.what());
        return 1;
    }
}
