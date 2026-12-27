// Compara o que calcular_carteira gravou com os números do sistema de referência. Regras em qf/xasset/book_io/compare.hpp
//
//   comparar_referencia out/exemplo data/carteira_exemplo
//     --mtm-bp 0.5   --va-pct 2   --sigmas 3   --perfil-pct 5      tolerâncias
//
// Grava diferencas.csv na primeira pasta. Sai com 0 se tudo o que está na referência bateu, 1 se algo ficou fora ou falta aqui,
// 2 se não deu para comparar.
#include <cstdio>

#include "qf/xasset/book_io/compare.hpp"

using namespace qf::xa::book_io;

int main(int argc, char** argv) {
    try {
        std::vector<std::string> at;
        Tolerances tol;
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            double* to = a == "--mtm-bp" ? &tol.mtm_bp : a == "--va-pct" ? &tol.va_pct : a == "--sigmas" ? &tol.sigmas : a == "--perfil-pct" ? &tol.profile_pct : nullptr;
            if (to) {
                if (i + 1 >= argc) throw std::invalid_argument("falta o valor de " + a);
                *to = parse_number(argv[++i]);
                if (!(*to >= 0.0)) throw std::invalid_argument(a + ": >= 0");
            } else if (a[0] == '-') throw std::invalid_argument("opcao desconhecida: " + a);
            else at.push_back(a);
        }
        if (at.size() != 2) throw std::invalid_argument("uso: comparar_referencia PASTA_DO_RESULTADO PASTA_DA_REFERENCIA [--mtm-bp X] [--va-pct X] [--sigmas X] [--perfil-pct X]");
        Issues issues;
        const Comparison c = compare(at[0], at[1], tol, issues);
        for (const Issue& i : issues.all()) std::printf("%s\n", str(i).c_str());
        if (issues.errors()) return 2;
        std::ofstream f(at[0] + "/diferencas.csv", std::ios::binary);
        if (!f) throw std::runtime_error("nao consegui gravar " + at[0] + "/diferencas.csv");
        f << "nivel,id,grupo,medida,aqui,referencia,diferenca,limite,bp_do_notional,situacao,pista\n";
        for (const auto& r : c.rows)
            f << r.level << ',' << r.id << ',' << r.group << ',' << r.measure << ',' << num(r.value) << ',' << num(r.reference) << ',' << num(r.gap()) << ',' << num(r.limit) << ','
              << num(r.notional > 0.0 ? 1e4 * r.gap() / r.notional : 0.0) << ',' << r.status << ',' << r.hint << '\n';
        f.close();
        std::printf("Tolerancias: mtm %g bp do notional; VAs %g erros padrao + %g%%; perfis %g%% do pico\n\n", tol.mtm_bp, tol.sigmas, tol.va_pct, tol.profile_pct);
        std::printf("%-12s %-22s %-6s %6s %6s %6s %6s %6s   %s\n", "nivel", "grupo", "medida", "total", "ok", "fora", "falta", "s/ref", "pior caso");
        for (const auto& s : summarize(c)) {
            std::string note;
            if (s.worst) note = s.worst->id + ": aqui " + num(s.worst->value) + ", la " + num(s.worst->reference) + (s.worst->hint.empty() ? "" : "  [" + s.worst->hint + "]");
            if (s.ratio) note += "  [todos com a mesma razao " + num(std::round(1e4 * *s.ratio) / 1e4) + "]";
            std::printf("%-12s %-22s %-6s %6zu %6zu %6zu %6zu %6zu   %s\n", s.level.c_str(), s.group.c_str(), s.measure.c_str(), s.n, s.ok, s.out, s.missing, s.alone, note.c_str());
        }
        const std::size_t bad = c.count("fora") + c.count("falta_aqui"), known = c.rows.size() - c.count("sem_referencia");
        std::printf("\n%zu comparados: %zu ok, %zu fora, %zu faltam aqui, %zu so existem aqui (sem referencia). Detalhe em %s/diferencas.csv\n", known, c.count("ok"), c.count("fora"), c.count("falta_aqui"),
                    c.count("sem_referencia"), at[0].c_str());
        return bad || !known ? 1 : 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "erro: %s\n", e.what());
        return 2;
    }
}
