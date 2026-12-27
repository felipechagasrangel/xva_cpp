// Vol da PCA (HJM) x Hull-White de 1, 2 e 3 fatores, no mesmo motor e nas mesmas curvas (docs/conceitos/vol_hull_white.md).
//   demo_hull_white [mercado.txt] [caminhos=20000] [prazo do ajuste, em anos: 0 = todos os tenors]
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "qf/xasset/hull_white_vol.hpp"
#include "qf/xasset/swap.hpp"

using namespace qf::xa::gmc;

int main(int argc, char** argv) try {
    const std::string path = argc > 1 ? argv[1] : "data/mercado_2026-12-23.txt";
    const std::size_t paths = argc > 2 ? std::stoul(argv[2]) : 20000;
    const double years = argc > 3 ? std::stod(argv[3]) : 0.0;
    const GenericMarket pca = read_market(path).market;
    std::map<std::string, HullWhiteVol> par[4];
    std::vector<GenericMarket> mkt{pca};
    for (std::size_t J = 1; J <= 3; ++J) mkt.push_back(hull_white_market(pca, J, &par[J], years));
    const char* names[] = {"PCA (HJM)", "Hull-White 1F", "Hull-White 2F", "Hull-White 3F"};

    std::printf("1. O AJUSTE\n\n  curva  fatores  reversao a (por ano)     sigma (bp/ano)          erro na vol   variancia\n");
    for (const char* c : {"DI", "USD", "DAP"})
        for (std::size_t J = 1; J <= 3; ++J) {
            const HullWhiteVol& p = par[J].at(c);
            if (p.factors() < J) continue;
            std::printf("  %-6s %4zu    ", c, J);
            for (std::size_t k = 0; k < 3; ++k) k < J ? std::printf("%7.3f", p.a[k]) : std::printf("%7s", "");
            for (std::size_t k = 0; k < 3; ++k) k < J ? std::printf("%8.0f", 1e4 * p.sigma[k]) : std::printf("%8s", "");
            std::printf("  %8.1f%%  %8.1f%%\n", 100 * p.rel_err, 100 * p.var_ratio);
        }
    const std::size_t di = pca.curve("DI");
    std::printf("\n  vol total do DI (bp/ano)      3m      1y      2y      5y     10y     20y\n");
    auto cov = [&](const GenericMarket& m, std::size_t d, std::size_t e) {
        const auto& c = m.curves[di];
        double s = 0.0;
        for (std::size_t i = 0; i < c.vol.size(); ++i)
            for (std::size_t j = 0; j < c.vol.size(); ++j) s += c.vol[i][d] * m.corr.rho(c.factor_name(i), c.factor_name(j)) * c.vol[j][e];
        return s;
    };
    for (std::size_t k = 0; k < 4; ++k) {
        std::printf("  %-22s", names[k]);
        for (std::size_t d : {3, 12, 24, 60, 120, 240}) std::printf("%8.0f", 1e4 * std::sqrt(cov(mkt[k], d, d)));
        std::printf("\n");
    }
    std::printf("\n  correlacao com o 10y          3m      1y      2y      5y\n");
    for (std::size_t k = 0; k < 4; ++k) {
        std::printf("  %-22s", names[k]);
        for (std::size_t d : {3, 12, 24, 60}) std::printf("%8.2f", cov(mkt[k], d, 120) / std::sqrt(cov(mkt[k], d, d) * cov(mkt[k], 120, 120)));
        std::printf("\n");
    }

    const double fx = pca.scalars[pca.scalar("USDBRL")].S0, mm = 1e6;
    std::vector<GenericNettingSet> sets;
    auto add = [&](const char* id, std::vector<GenericTrade> t, bool margin = false) {
        GenericNettingSet n;
        n.id = id, n.trades = std::move(t), n.hazard = flat_curve(0.03);
        if (margin) {
            auto& c = n.csa.emplace();
            c.threshold_cpty = c.threshold_own = c.mta_cpty = c.mta_own = 0.0, c.mpor_days = 10;
        }
        sets.push_back(std::move(n));
    };
    add("pre 10y", {fixed_vs_cdi("A", "DI", 0.14, 10.0, 10 * mm, true)});
    add("pre 10y, CSA", {fixed_vs_cdi("B", "DI", 0.14, 10.0, 10 * mm, true)}, true);
    add("curva: 2y x 10y", {fixed_vs_cdi("C", "DI", 0.135, 2.0, 30 * mm, true), fixed_vs_cdi("D", "DI", 0.14, 10.0, 10 * mm, false)});
    add("curva, CSA", {fixed_vs_cdi("E", "DI", 0.135, 2.0, 30 * mm, true), fixed_vs_cdi("F", "DI", 0.14, 10.0, 10 * mm, false)}, true);
    add("USD x CDI 5y", {foreign_vs_cdi("G", "DI", "USDBRL", 0.055, 5.0, 10 * mm / fx, 10 * mm, true)});
    add("IPCA x CDI 15y", {foreign_vs_cdi("H", "DI", "IPCA", 0.075, 15.0, 10 * mm, 10 * mm, true)});
    GenericConfig cfg;
    cfg.n_paths = paths;
    cfg.own.hazard = flat_curve(0.01);
    cfg.funding_collateral = FundingCollateral::FromCsa;
    FundingCurves fund;
    fund.borrow = flat_curve(0.01), fund.lend = flat_curve(0.005);

    std::printf("\n2. CVA E FVA POR NETTING SET (R$; entre parenteses, contra a PCA)\n");
    std::vector<GenericResult> r;
    double se_rel[6]{};
    for (const auto& m : mkt) r.push_back(GenericEngine(m, sets, fund, cfg).run());
    for (std::size_t n = 0; n < sets.size(); ++n) {  // erro padrao de cada netting set, isolado, na PCA
        const GenericResult x = GenericEngine(pca, {sets[n]}, fund, cfg).run();
        se_rel[n] = x.cva_se / x.cva;
    }
    for (int what = 0; what < 2; ++what) {
        std::printf("\n  %-18s", what ? "FVA" : "CVA");
        for (auto s : names) std::printf("%20s", s);
        std::printf(what ? "\n" : "%12s\n", "e.p.");
        for (std::size_t n = 0; n < sets.size(); ++n) {
            std::printf("  %-18s", sets[n].id.c_str());
            for (std::size_t k = 0; k < 4; ++k) {
                auto v = [&](std::size_t q) { return what ? r[q].funding[n].fva : r[q].sets[n].cva; };
                std::printf("%12.0f (%+4.0f%%)", v(k), 100.0 * (v(k) / v(0) - 1.0));
            }
            if (!what) std::printf("%11.1f%%", 100 * se_rel[n]);
            std::printf("\n");
        }
    }

    std::printf("\n3. EPE DESCONTADA DA CURVA 2y x 10y (mil R$)\n\n  %-22s", "");
    const std::vector<double> ts{0.5, 1.0, 1.5, 3.0, 5.0};
    for (double t : ts) std::printf("%7.1fy", t);
    std::printf("\n");
    for (std::size_t k = 0; k < 4; ++k) {
        std::printf("  %-22s", names[k]);
        for (double t : ts) {
            std::size_t e = 0;
            while (e + 1 < r[k].t.size() && r[k].t[e] < t - 1e-9) ++e;
            std::printf("%8.1f", 1e-3 * r[k].sets[2].epe[e]);
        }
        std::printf("\n");
    }

    // a mesma historia sem simular: vol do valor do livro hoje, raiz de w' C w, com w = dV/df de cada forward
    std::printf("\n  VOL DO VALOR HOJE (mil R$/ano), conta exata, sem simulacao\n\n  %-22s%12s%12s%12s\n", "", "2y", "10y", "2y x 10y");
    for (std::size_t k = 0; k < 4; ++k) {
        const auto& c = pca.curves[di];
        auto weights = [&](const GenericTrade& t) {
            std::vector<double> w(c.f0.size(), 0.0);
            for (const auto& f : t.flows) {
                const auto n = static_cast<std::size_t>(std::lround(f.t_pay * 12.0));
                double s = 0.0;
                for (std::size_t d = 0; d < n; ++d) s += c.f0[d] / 12.0;
                for (std::size_t d = 1; d < n; ++d) w[d] -= f.amount * std::exp(-s) / 12.0;
            }
            return w;
        };
        auto a = weights(sets[2].trades[0]), b = weights(sets[2].trades[1]);
        auto vol = [&](double x, double y) {
            std::vector<double> g(mkt[k].curves[di].vol.size(), 0.0);
            for (std::size_t i = 0; i < g.size(); ++i)
                for (std::size_t d = 1; d < a.size(); ++d) g[i] += (x * a[d] + y * b[d]) * mkt[k].curves[di].vol[i][d];
            double s = 0.0;
            for (std::size_t i = 0; i < g.size(); ++i)
                for (std::size_t j = 0; j < g.size(); ++j) s += g[i] * g[j] * mkt[k].corr.rho(c.factor_name(i), c.factor_name(j));
            return 1e-3 * std::sqrt(s);
        };
        std::printf("  %-22s%12.0f%12.0f%12.0f\n", names[k], vol(1, 0), vol(0, 1), vol(1, 1));
    }

    std::printf("\n4. VEGA E TEMPO\n\n");
    cfg.vega = true;
    cfg.n_paths = paths / 4;
    for (std::size_t k : {0u, 1u, 3u}) {
        const GenericEngine e(mkt[k], sets, fund, cfg);
        const GenericResult p = e.run(), v = e.run(SensMode::Hybrid);
        std::size_t rows = 0;
        for (const auto& c : mkt[k].curves) rows += k ? 2 * c.vol.size() : c.vol.size() * c.f0.size();
        std::printf("  %-14s preco %.2f s, preco + deltas + vegas %.2f s; %zu numeros de vega de juros\n", names[k], p.seconds, v.seconds, rows);
        if (!k) continue;
        for (const char* c : {"DI", "USD", "DAP"}) {
            const HullWhiteVega g = hull_white_vega(v.vcva.curve[mkt[k].curve(c)], par[k].at(c), 1.0 / 12.0);
            for (std::size_t j = 0; j < g.a.size(); ++j)
                std::printf("      %-4s fator %zu:  CVA por +1 bp em sigma %+8.0f;  por +0,01 em a %+8.0f\n", c, j + 1, 1e-4 * g.sigma[j], 0.01 * g.a[j]);
        }
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "erro: %s\n", e.what());
    return 1;
}
