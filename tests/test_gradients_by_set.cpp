// Vários netting sets num Monte Carlo só, com as derivadas de cada um (GenericConfig::gradients_by_set). A carteira de exemplo
// inteira, com CDS, salto do câmbio, média, barreira, lookback e americana: a soma é a da rodada comum, e cada parte, a do choque.
#include <cstdio>

#include "qf/xasset/book_io/report.hpp"

using namespace qf::xa::gmc;
using namespace qf::xa::book_io;

static int failures = 0;
static void check(bool ok, const char* what, double a, double b) {
    std::printf("%s %s: %.6g e %.6g\n", ok ? "[ OK  ]" : "[FALHOU]", what, a, b);
    failures += !ok;
}
// Maior diferença entre a soma das partes e o total, relativa ao maior valor
static double gap(const std::vector<double>& total, const std::vector<std::vector<double>>& parts) {
    double d = 0.0, top = 0.0;
    for (std::size_t j = 0; j < total.size(); ++j) {
        double x = 0.0;
        for (const auto& p : parts) x += p[j];
        d = std::max(d, std::fabs(x - total[j])), top = std::max(top, std::fabs(total[j]));
    }
    return top > 0.0 ? d / top : d;
}
static std::vector<double> flat(const State& s) {
    std::vector<double> v = s.scalar;
    for (const auto& c : s.curve) v.insert(v.end(), c.begin(), c.end());
    return v;
}
static std::vector<double> flat(const VolState& s) {
    std::vector<double> v;
    for (const auto& c : s.curve)
        for (const auto& k : c) v.insert(v.end(), k.begin(), k.end());
    for (const auto& x : s.sigma) v.insert(v.end(), x.begin(), x.end());
    return v;
}

int main(int argc, char** argv) try {
    if (argc < 2) return std::fprintf(stderr, "uso: tests_gradients_by_set PASTA_DA_CARTEIRA\n"), 2;
    Case c;
    load_case(c, argv[1]);
    GenericConfig cfg = c.config;
    cfg.n_paths = 400, cfg.grid = GridKind::Monthly, cfg.pfe = false, cfg.vega = true, cfg.gradients_by_set = true;
    std::vector<GenericNettingSet> sets;
    for (const auto& b : c.data.books)
        for (const auto& n : b.sets) {
            sets.push_back(with_credit(c.data, n.rating, n.set));
            if (auto& k = sets.back().csa) k->mta_cpty = k->mta_own = 0.0;  // com MTA o choque salta, e não serve de prova
        }
    const auto engine = [&](const GenericConfig& g) { return sets_engine(c.data, c.data.market, sets, g); };
    const GenericEngine e = engine(cfg);
    const GenericResult r = e.run(SensMode::Hybrid);
    cfg.gradients_by_set = false;
    const GenericResult all = engine(cfg).run(SensMode::Hybrid);

    auto same = [&](const char* what, auto get) {
        std::vector<std::vector<double>> parts;
        for (const auto& g : r.by_set) parts.push_back(flat(get(g)));
        const double d = gap(flat(get(all)), parts);
        check(d < 1e-11, what, d, 0.0);
    };
    same("soma do delta do CVA", [](const auto& g) -> const State& { return g.dcva; });
    same("soma do delta do DVA", [](const auto& g) -> const State& { return g.ddva; });
    same("soma do delta do FVA", [](const auto& g) -> const State& { return g.dfva; });
    same("soma do delta do ColVA", [](const auto& g) -> const State& { return g.dcolva; });
    same("soma do delta do MVA", [](const auto& g) -> const State& { return g.dmva; });
    same("soma da vega do CVA", [](const auto& g) -> const VolState& { return g.vcva; });
    same("soma da vega do FVA", [](const auto& g) -> const VolState& { return g.vfva; });

    // cada netting set contra +-1 bp relativo no dolar, com os mesmos cenarios
    const std::size_t x = c.data.market.scalar("USDBRL");
    const double h = 1e-4, S0 = c.data.market.scalars[x].S0;
    State up = e.state(), dn = up;
    up.scalar[x] *= 1.0 + h, dn.scalar[x] *= 1.0 - h;
    const GenericResult a = e.run(SensMode::None, &up), b = e.run(SensMode::None, &dn);
    for (std::size_t n = 0; n < sets.size(); ++n) {
        const double cva = (a.sets[n].cva - b.sets[n].cva) / (2.0 * h * S0), fva = (a.funding[n].fva - b.funding[n].fva) / (2.0 * h * S0);
        check(std::fabs(r.by_set[n].dcva.scalar[x] - cva) < 2e-3 * std::fabs(cva), (sets[n].id + ", dCVA/dolar: AAD e choque").c_str(), r.by_set[n].dcva.scalar[x], cva);
        check(std::fabs(r.by_set[n].dfva.scalar[x] - fva) < 2e-3 * std::fabs(fva), (sets[n].id + ", dFVA/dolar: AAD e choque").c_str(), r.by_set[n].dfva.scalar[x], fva);
    }
    std::printf("\n%s\n", failures ? "HA FALHAS" : "tudo certo");
    return failures ? 1 : 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "erro: %s\n", e.what());
    return 1;
}
