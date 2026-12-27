// Quanto pesa, no CVA e no FVA, nao ter a curva de juros da moeda (docs/conceitos/moedas_sem_curva.md)
//   demo_moedas [mercado.txt] [moedas.csv] [caminhos=20000]
#include <cstdio>

#include "qf/xasset/currency.hpp"
#include "qf/xasset/swap.hpp"

using namespace qf::xa::gmc;

int main(int argc, char** argv) try {
    const GenericMarket base = read_market(argc > 1 ? argv[1] : "data/mercado_2026-12-23.txt").market;
    std::vector<CurrencyReport> rep;
    const GenericMarket m = add_currencies(base, argc > 2 ? argv[2] : "data/moedas_ilustrativo.csv", &rep);
    GenericConfig cfg;
    cfg.n_paths = argc > 3 ? std::stoul(argv[3]) : 20000;
    cfg.pfe = false;
    FundingCurves fund;
    fund.borrow = flat_curve(0.01), fund.lend = flat_curve(0.005);
    const double T = 5.0, mm = 1e7;
    auto book = [&](const GenericMarket& w, const std::string& pair, bool receive) {  // cupom ao par: a taxa que zera o swap na curva da moeda
        const auto& x = w.scalars[w.scalar(pair)];
        const auto f = detail_ccy::forwards_of(w, x.drift.foreign);
        double y = 0.0, ann = 0.0, P = 1.0;
        for (std::size_t j = 0; j < 60; ++j) {
            y += f[j] / 12.0, P = std::exp(-y);
            if (j % 6 == 5) ann += 0.5 * P;
        }
        GenericNettingSet n;
        n.id = pair, n.hazard = flat_curve(0.03);
        n.trades = {foreign_vs_cdi("S", "DI", pair, (1.0 - P) / ann, T, mm / x.S0, mm, receive)};
        return n;
    };

    std::printf("1. SWAP MOEDA x CDI, 5 ANOS, R$ 10 MI: CVA, FVA e o risco do drift (R$)\n\n  %-8s %-34s %-9s %9s %9s %22s %22s\n", "par", "origem da curva", "recebe", "CVA", "FVA", "CVA por +1pp na taxa", "FVA por +1pp na taxa");
    for (const auto& c : rep)
        for (const bool rec : {true, false}) {
            const GenericResult r = GenericEngine(m, {book(m, c.pair, rec)}, fund, cfg).run(SensMode::Hybrid);
            const std::size_t k = m.curve(m.scalars[m.scalar(c.pair)].drift.foreign);
            double a = 0.0, b = 0.0;
            for (double v : r.dcva.curve[k]) a += 0.01 * v;
            for (double v : r.dfva.curve[k]) b += 0.01 * v;
            std::printf("  %-8s %-34s %-9s %9.0f %9.0f %14.0f (%+3.0f%%) %14.0f (%+3.0f%%)\n", c.pair.c_str(), c.source.c_str(), rec ? "moeda" : "CDI", r.cva, r.fva, a, 100 * a / r.cva, b, 100 * b / std::fabs(r.fva));
        }

    // o USD tem curva com vol: da para medir o que se perde tratando a taxa da moeda como deterministica
    std::printf("\n2. O QUE SE PERDE COM A TAXA DA MOEDA SEM VOL, medido no dolar\n\n  %-34s %9s %9s\n", "swap USD x CDI, 5 anos", "CVA", "FVA");
    GenericMarket still = base;
    for (auto& row : still.curves[still.curve("USD")].vol) std::fill(row.begin(), row.end(), 0.0);
    // o resultado depende da correlacao entre a taxa e o cambio: os dois efeitos (variancia e covariancia) podem se cancelar
    auto with_rho = [&](double r) {
        std::vector<std::string> names(base.corr.size());
        for (const auto& [n, i] : base.corr.index()) names[i] = n;
        std::vector<double> R;
        for (const auto& x : names)
            for (const auto& y : names) {
                const bool ux = x.rfind("USD#", 0) == 0, uy = y.rfind("USD#", 0) == 0;
                R.push_back(x == y ? 1.0 : ux != uy ? ((x == "USD#0" && y == "USDBRL") || (y == "USD#0" && x == "USDBRL") ? r : 0.0) : base.corr.rho(x, y));
            }
        GenericMarket m2 = base;
        m2.corr = CorrelationData(names, R);
        return m2;
    };
    const GenericMarket neg = with_rho(-0.4), zero = with_rho(0.0), pos = with_rho(0.4);
    const GenericResult d = GenericEngine(still, {book(still, "USDBRL", true)}, fund, cfg).run();
    std::printf("  %-34s %9.0f %9.0f   (erro padrao do CVA: %.0f)\n", "taxa do dolar deterministica", d.cva, d.fva, d.cva_se);
    const std::pair<const char*, const GenericMarket*> rows[] = {{"com vol, correlacoes historicas", &base}, {"com vol, correlacao -40% c/ cambio", &neg}, {"com vol, correlacao zero", &zero}, {"com vol, correlacao +40% c/ cambio", &pos}};
    for (const auto& [name, w] : rows) {
        const GenericResult r = GenericEngine(*w, {book(*w, "USDBRL", true)}, fund, cfg).run();
        std::printf("  %-34s %9.0f %9.0f   (a deterministica erra %+.1f%% e %+.1f%%)\n", name, r.cva, r.fva, 100 * (d.cva / r.cva - 1), 100 * (d.fva / r.fva - 1));
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "demo_moedas: %s\n", e.what());
    return 1;
}
