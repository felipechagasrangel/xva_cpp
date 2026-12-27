// HJM gaussiano de 1 fator com drift discreto, grade mensal até 25 anos (docs/arquitetura/guia_hjm_mensal.md, §10).
//
//   1. O nível: E[1/B(T)] contra a curva de hoje; drift discreto x contínuo, por h
//   2. A dinâmica: EPE de um DI x Pré 5y no HJM contra o Hull-White (fórmula e MC exato)
//   3. Tempo e RAM: cubo inteiro x acumular por caminho
//
// Uso: demo_hjm [pares antitéticos]

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

#include "qf/xasset/example_market.hpp"
#include "qf/xasset/hjm.hpp"
#include "qf/xasset/netting.hpp"
#include "qf/xasset/xva.hpp"
#include "report.hpp"

using namespace qf::xa;

namespace {

double seconds_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

}  // namespace

int main(int argc, char** argv) {
    const std::size_t n = report::paths_from_args(argc, argv, 20000);
    const Market m = example_brl_market();
    std::printf("\nMercado de exemplo, curva DI: Hull-White a = %.3f, sigma = %.4f (vol normal)\n", m.rates[0].a,
                m.rates[0].sigma);
    std::printf("HJM com sigma(t,T) = sigma e^{-a(T-t)}: o mesmo modelo, simulado pela curva inteira.\n");

    // ---- 1. nível -------------------------------------------------------------
    report::title("1. O nivel: E[1/B(T)] / P(0,T) - 1, em bp");
    const double show[] = {1, 5, 10, 15, 20, 25};
    std::printf("\n  Exato (o modelo e gaussiano: a esperanca tem formula fechada, sem ruido de MC)\n");
    std::printf("  %-22s", "drift, passo");
    for (double T : show) std::printf(" %9.0fy", T);
    std::printf("\n");
    struct Case {
        const char* name;
        double h;
        HjmDrift d;
    };
    const Case cases[] = {{"discreto, mensal", 1.0 / 12.0, HjmDrift::Discrete},
                          {"continuo, mensal", 1.0 / 12.0, HjmDrift::Continuous},
                          {"continuo, semanal", 1.0 / 52.0, HjmDrift::Continuous},
                          {"continuo, diario", 1.0 / 252.0, HjmDrift::Continuous}};
    for (const Case& c : cases) {
        const GaussianHjm1F hjm(m, 0, {c.h, 25.0, c.d});
        const std::vector<double> b = hjm.level_bias_exact();
        std::printf("  %-22s", c.name);
        for (double T : show) std::printf(" %10.4f", 1e4 * b[hjm.index_of(T) - 1]);
        std::printf("\n");
    }

    std::printf("\n  Monte Carlo, %zu pares antiteticos (o teste que voce roda no seu sistema; +- = 1 erro-padrao)\n",
                n);
    std::printf("  %-22s", "drift, passo");
    for (double T : show) std::printf(" %13.0fy", T);
    std::printf("\n");
    for (const Case& c : {cases[0], cases[1]}) {
        const GaussianHjm1F hjm(m, 0, {c.h, 25.0, c.d});
        const HjmMartingale r = hjm_martingale(hjm, n, 7);
        std::printf("  %-22s", c.name);
        for (double T : show) {
            const std::size_t k = hjm.index_of(T) - 1;
            std::printf(" %7.2f+-%5.2f", 1e4 * (r.mean[k] / r.p0[k] - 1.0), 1e4 * r.se[k] / r.p0[k]);
        }
        std::printf("\n");
    }
    std::printf(
        "\n  Discreto: zero (ate o arredondamento) em todos os prazos, com passo mensal.\n"
        "  Continuo: vies que cresce com T^2 e cai proporcional a h. No MC, o vies de 25y\n"
        "  fica abaixo do erro-padrao: o teste de martingal precisa de MUITOS caminhos (ou\n"
        "  da conta exata) para pegar um drift errado nos prazos longos.\n");

    // ---- 2. dinâmica ----------------------------------------------------------
    report::title("2. A dinamica: EPE* de um DI x Pre 5y par (10 MM, recebe pre)");
    SwapDiPre sw{0.0, 5.0, 0.0, 1e7, true};
    sw.fixed_rate = par_rate(sw, m);
    const GaussianHjm1F h_left(m, 0, {1.0 / 12.0, 5.0, HjmDrift::Discrete, HjmVol::Left});
    const GaussianHjm1F h_rms(m, 0, {1.0 / 12.0, 5.0, HjmDrift::Discrete, HjmVol::StepRms});
    const GaussianHjm1F h_bond(m, 0, {1.0 / 12.0, 5.0, HjmDrift::Discrete, HjmVol::BondRms});
    const GaussianHjm1F h_week(m, 0, {1.0 / 52.0, 5.0, HjmDrift::Discrete, HjmVol::Left});
    const HjmProfile p_left = hjm_epe_pre(h_left, sw, n, 11);
    const HjmProfile p_rms = hjm_epe_pre(h_rms, sw, n, 11);
    const HjmProfile p_bond = hjm_epe_pre(h_bond, sw, n, 11);
    const HjmProfile p_week = hjm_epe_pre(h_week, sw, n, 11);
    NettingSet ns("NS", "C", "C");
    ns.add_trade({"T", "", "", sw});
    XvaConfig cfg;
    cfg.n_sims = 2 * n;
    cfg.max_dt = 1.0 / 12.0;
    const NettingSetProfile ex = netting_set_profile(ns, m, m, cfg);

    std::printf("\n  EPE* e erro contra a formula do HW. Todas as colunas HJM usam o drift discreto.\n");
    std::printf("\n  %5s %9s | %17s | %17s %17s %17s | %17s\n", "", "HW", "HW MC exato", "HJM mensal", "HJM mensal",
                "HJM mensal", "HJM semanal");
    std::printf("  %5s %9s | %17s | %17s %17s %17s | %17s\n", "t", "formula", "(passo mensal)", "vol Left",
                "vol StepRms", "vol BondRms", "vol Left");
    double w_ex = 0, w_left = 0, w_rms = 0, w_bond = 0, w_week = 0;
    auto rel = [&](double x, double t, double& worst) {
        const double e = x / hw_epe_pre_analytic(m, sw, t) - 1.0;
        worst = std::max(worst, std::fabs(e));
        return 100.0 * e;
    };
    for (std::size_t i = 6; i < p_left.t.size(); i += 6) {
        const double t = p_left.t[i];
        const std::size_t iw = h_week.index_of(std::round(t * 52.0) / 52.0);
        std::printf("  %5.2f %9.0f | %8.0f (%+5.2f%%) | %8.0f (%+5.2f%%) %8.0f (%+5.2f%%) %8.0f (%+5.2f%%) | %8.0f (%+5.2f%%)\n",
                    t, hw_epe_pre_analytic(m, sw, t), ex.epe_disc[i], rel(ex.epe_disc[i], t, w_ex),
                    p_left.epe_disc[i], rel(p_left.epe_disc[i], t, w_left), p_rms.epe_disc[i],
                    rel(p_rms.epe_disc[i], t, w_rms), p_bond.epe_disc[i], rel(p_bond.epe_disc[i], t, w_bond),
                    p_week.epe_disc[iw], rel(p_week.epe_disc[iw], p_week.t[iw], w_week));
    }
    std::printf("\n  maior |erro|: HW MC %.2f%%, Left %.2f%%, StepRms %.2f%%, BondRms %.2f%%, semanal Left %.2f%%\n",
                100 * w_ex, 100 * w_left, 100 * w_rms, 100 * w_bond, 100 * w_week);
    std::printf("  erro-padrao do MC do HJM (1 sigma), em %% da EPE: t = 0,5: %.2f%%  t = 2,5: %.2f%%  t = 4,5: %.2f%%\n",
                100 * p_bond.epe_se[6] / p_bond.epe_disc[6], 100 * p_bond.epe_se[30] / p_bond.epe_disc[30],
                100 * p_bond.epe_se[54] / p_bond.epe_disc[54]);

    // erro de discretização puro: EPE exata do modelo discreto (fórmula, sem MC) contra o HW
    std::printf("\n  Erro de discretizacao SEM ruido de MC (EPE exata do modelo discreto / formula HW - 1),\n");
    std::printf("  pior data e media nas datas:\n");
    std::printf("  %-10s %-9s %12s %12s\n", "passo", "vol", "pior", "medio");
    for (const auto& [hh, hname] : {std::pair<double, const char*>{1.0 / 12.0, "mensal"}, {1.0 / 52.0, "semanal"}})
        for (const auto& [vol, vname] : {std::pair<HjmVol, const char*>{HjmVol::Left, "Left"},
                                         {HjmVol::StepRms, "StepRms"}, {HjmVol::BondRms, "BondRms"}}) {
            const GaussianHjm1F g(m, 0, {hh, 5.0, HjmDrift::Discrete, vol});
            const std::size_t K = g.index_of(sw.maturity);
            double worst = 0.0, avg = 0.0;
            for (std::size_t i = 1; i < K; ++i) {
                const double e = hjm_epe_pre_exact(g, sw, i) / hw_epe_pre_analytic(m, sw, g.time(i)) - 1.0;
                if (std::fabs(e) > std::fabs(worst)) worst = e;
                avg += e / static_cast<double>(K - 1);
            }
            std::printf("  %-10s %-9s %+11.3f%% %+11.3f%%\n", hname, vname, 100 * worst, 100 * avg);
        }

    const CreditCurve C = CreditCurve::flat("C", 0.02, 0.4);
    auto cva_of = [&](const std::vector<double>& t, auto epe) {
        double c = 0.0;
        for (std::size_t i = 0; i < t.size(); ++i) {
            const double t1 = i + 1 < t.size() ? t[i + 1] : sw.maturity;
            c += C.lgd() * epe(i) * C.default_prob(t[i], t1);
        }
        return c;
    };
    const auto& tg = p_left.t;
    const double cva_ref = cva_of(tg, [&](std::size_t i) { return i ? hw_epe_pre_analytic(m, sw, tg[i]) : 0.0; });
    std::printf("\n  CVA (grade mensal, lambda 2%%, R 40%%): formula HW %.0f", cva_ref);
    for (const auto& [name, p] : {std::pair<const char*, const HjmProfile*>{"Left", &p_left},
                                  {"StepRms", &p_rms}, {"BondRms", &p_bond}}) {
        const double c = cva_of(tg, [&](std::size_t i) { return p->epe_disc[i]; });
        std::printf(", %s %.0f (%+.2f%%)", name, c, 100 * (c / cva_ref - 1));
    }
    std::printf("\n");
    std::printf(
        "\n  O drift discreto acerta o NIVEL. O resto e DINAMICA, e o que se acerta e o que\n"
        "  se calibra: Left (Euler puro) subestima a variancia; StepRms acerta a variancia\n"
        "  de cada FORWARD no passo e so tira parte do erro; BondRms acerta a variancia de\n"
        "  cada TITULO DESCONTADO P(t,T)/B(t) - que e o que o MtM usa - e a EPE fica exata\n"
        "  (so erro de MC). Refinar o passo tambem funciona, mas custa ~h^-2 em CPU.\n");

    // ---- 3. tempo e RAM ---------------------------------------------------------
    report::title("3. Tempo e RAM, 25 anos com passo mensal");
    const GaussianHjm1F h25(m, 0, {1.0 / 12.0, 25.0, HjmDrift::Discrete});
    const std::size_t M = h25.n_forwards();
    const auto t0 = std::chrono::steady_clock::now();
    (void)hjm_martingale(h25, n, 3);
    const double secs = seconds_since(t0);
    const double cube = 2.0 * n * static_cast<double>(M) * static_cast<double>(M) * 8.0;
    std::printf("\n  vertices por curva: %zu, datas: %zu, caminhos: %zu (%zu pares), 1 thread\n", M, M, 2 * n, n);
    std::printf("  tempo: %.2f s (%.1f us por caminho; cada passo atualiza ate %zu forwards)\n", secs,
                1e6 * secs / (2.0 * n), M);
    std::printf("  RAM do cubo inteiro (caminhos x datas x vertices x 8 B): %.1f GB\n", cube / 1e9);
    std::printf("  RAM acumulando por caminho (2 caminhos x %zu forwards x 8 B + somadores): %.1f KB\n", M,
                (2.0 * M * 8.0 + 2.0 * M * 8.0) / 1e3);
    std::printf(
        "\n  Acumulando as medias durante a simulacao, a RAM nao depende do numero de\n"
        "  caminhos (docs/arquitetura/guia_hjm_mensal.md, secao 5). O custo de CPU e ~M^2/2 por caminho: a curva\n"
        "  inteira anda em cada passo.\n");
    return 0;
}
