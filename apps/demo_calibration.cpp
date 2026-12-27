// Dados reais + as duas vias de calibração + perfil de exposição.
//
//   1. Mercado de hoje, lido de data/market_history.csv (fontes públicas)
//   2. Via HISTÓRICA: vols, HW (a, sigma), drift com erro padrão, correlações
//   3. Via IMPLÍCITA: HW nas vols de caplet/IDI, bootstrap da vol do câmbio
//      (cotações ILUSTRATIVAS em data/implied_vols_ilustrativo.csv)
//   4. De onde veio cada parâmetro do XVA
//   5. Perfis de exposição dos swaps par de hoje: PFE (real, histórica) x XVA
//      (neutra, implícita), e CVA
//   6. Quanto a escolha do drift muda o PFE
//   7. Vega por faixa do swap cambial no mercado do XVA (AAD)
//
// Uso: demo_calibration [n_simulacoes] [pasta data]

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "qf/xasset/brl_swaps.hpp"
#include "qf/xasset/calibration.hpp"
#include "qf/xasset/data.hpp"
#include "qf/xasset/engine.hpp"
#include "qf/xasset/exposure.hpp"
#include "report.hpp"

#ifndef XVA_DATA_DIR
#define XVA_DATA_DIR "data"
#endif

using namespace qf::xa;

static void show_today(const History& h, const Market& m) {
    report::title("1. Mercado de hoje (fontes publicas; ver docs/conceitos/calibracao_e_medidas.md)");
    std::printf("\n  Serie: %zu fins de mes, de %s a %s. Data base: %s\n", h.size(), h.dates.front().c_str(),
                h.dates.back().c_str(), h.dates.back().c_str());
    for (const auto& r : m.rates) {
        std::printf("\n  %-5s (%s)\n   ", r.name.c_str(),
                    r.comp == Compounding::Exp252 ? "252 exponencial" : "linear 360");
        for (double p : r.pillars) std::printf(" %8s", tenor_label(p).c_str());
        std::printf("\n   ");
        for (double v : r.rates) std::printf(" %7.2f%%", 100 * v);
        std::printf("\n");
    }
    std::printf("\n  USDBRL (PTAX) %.4f    IPCA numero-indice (base 100 em set/2021) %.2f\n", m.spots[0].spot,
                m.spots[1].spot);
}

static void show_historical(const HistoricalEstimate& e, const Market& m) {
    report::title("2. Via HISTORICA (PFE): o que a serie mensal diz");
    std::printf("\n  %zu variacoes mensais em %.1f anos\n", e.n_obs, e.years);
    for (const auto& c : e.curves) {
        std::printf("\n  %s: HW a = %.3f, sigma = %.0f bp/ano\n", c.name.c_str(), c.a, c.sigma * 1e4);
        std::printf("    %-8s %12s %12s\n", "vertice", "vol obs (bp)", "HW (bp)");
        for (std::size_t i = 0; i < c.tenors.size(); ++i)
            std::printf("    %-8s %12.0f %12.0f\n", tenor_label(c.tenors[i]).c_str(), c.obs_vol[i] * 1e4,
                        c.model_vol[i] * 1e4);
    }
    std::printf("\n  %-9s %8s %22s\n", "spot", "vol", "drift mu (+/- 1 EP)");
    for (const auto& s : e.spots)
        std::printf("  %-9s %7.2f%% %10.2f%% +/- %5.2f%%\n", s.name.c_str(), 100 * s.vol, 100 * s.mu, 100 * s.mu_se);
    std::printf(
        "\n  Repare no erro padrao do drift do cambio: com 5 anos de dados, mu nao e\n"
        "  distinguivel de zero (nem de 20%%). Vol se estima bem; drift, nao. Por isso\n"
        "  o drift do PFE costuma ser zero ou o neutro ao risco, e nao o estimado.\n");

    std::printf("\n  Correlacao historica dos choques (shrinkage %.2f):\n  %9s", e.shrinkage, "");
    for (std::size_t j = 0; j < m.n_drivers(); ++j) std::printf(" %8s", m.driver_name(j).c_str());
    std::printf("\n");
    for (std::size_t i = 0; i < m.n_drivers(); ++i) {
        std::printf("  %-9s", m.driver_name(i).c_str());
        for (std::size_t j = 0; j < m.n_drivers(); ++j) std::printf(" %8.2f", e.corr[i][j]);
        std::printf("\n");
    }
}

static void show_implied(const ImpliedQuotes& q, const TwoWayCalibration& cal) {
    report::title("3. Via IMPLICITA (XVA): cotacoes ILUSTRATIVAS -> parametros do modelo");
    const RateFactor& di = cal.xva.rates[0];
    std::printf("\n  DI: HW calibrado a = %.3f, sigma = %.0f bp/ano  (historico: a = %.3f, sigma = %.0f bp)\n", di.a,
                di.sigma * 1e4, cal.hist.curves[0].a, cal.hist.curves[0].sigma * 1e4);
    std::printf("    %-8s %-7s %14s %14s\n", "expiry", "tenor", "vol cotada bp", "vol HW bp");
    for (const auto& x : q.rates_of("DI"))
        std::printf("    %-8s %-7s %14.0f %14.0f\n", tenor_label(x.expiry).c_str(), tenor_label(x.tenor).c_str(),
                    x.vol * 1e4, hw_normal_vol(di.a, di.sigma, x.expiry, x.tenor) * 1e4);

    const SpotFactor& fx = cal.xva.spots[0];
    std::printf("\n  USDBRL: vol implicita ATM -> vol do spot por faixa no modelo\n");
    std::printf("    %-8s %10s %14s %22s\n", "expiry", "implicita", "vol da faixa", "se usasse a implicita*");
    for (std::size_t i = 0; i < fx.vol_term.size(); ++i) {
        const double T = fx.vol_times[i];
        const double quote = q.spots_of("USDBRL")[i].vol;
        // implícita que o modelo daria se a vol do spot fosse a própria cotação (constante)
        const double naive = std::sqrt(model_log_variance(cal.xva, 0, T, {}, {quote}) / T);
        std::printf("    %-8s %9.2f%% %13.2f%% %21.2f%%\n", tenor_label(T).c_str(), 100 * quote, 100 * fx.vol_term[i],
                    100 * naive);
    }
    std::printf(
        "\n  * vol implicita que sairia do modelo usando a cotacao direto como vol do spot.\n"
        "    A diferenca e a variancia que os juros estocasticos (DI, cupom) e as\n"
        "    correlacoes ja colocam em ln S. O bootstrap desconta isso.\n");
}

struct ProfileRow {
    const char* name;
};

template <class Swap>
static void show_profiles(const char* title, const Swap& sw, const TwoWayCalibration& cal, std::size_t n) {
    report::title(title);
    const ExposureProfile pfe = exposure_profile(sw, cal.pfe, cal.xva, n, 7, 0.25);
    const ExposureProfile xva = exposure_profile(sw, cal.xva, cal.xva, n, 7, 0.25);
    std::printf("\n  Simulacao PFE: medida real, vols historicas; drift zero no cambio, a termo no IPCA.\n");
    std::printf("  Simulacao XVA: neutra ao risco, vols implicitas. MtM sempre no modelo XVA.\n");
    std::printf("\n  %6s | %12s %12s | %12s %12s %12s | %12s\n", "t", "EE  PFE", "PFE 97,5%", "EE  XVA", "PFE97,5 XVA",
                "EPE desc.", "E[D V] XVA");
    for (std::size_t i = 0; i < pfe.t.size(); ++i)
        std::printf("  %6.2f | %12.0f %12.0f | %12.0f %12.0f %12.0f | %12.0f\n", pfe.t[i], pfe.ee[i], pfe.pfe[i],
                    xva.ee[i], xva.pfe[i], xva.epe_disc[i], xva.mean_v_disc[i]);
    const double c = cva(xva, 0.60, 0.02, sw.maturity);
    std::printf("\n  CVA (LGD 60%%, hazard 2%%/ano, EPE descontada da via XVA): %.0f BRL\n", c);
    std::printf("  Pico do PFE: via historica %.0f, via implicita %.0f\n",
                *std::max_element(pfe.pfe.begin(), pfe.pfe.end()), *std::max_element(xva.pfe.begin(), xva.pfe.end()));
}

// Varia o drift de UM spot na simulação PFE (os outros ficam no padrão).
template <class Swap>
static void pfe_drift_table(const char* label, Swap sw, std::size_t spot, const History& h, const Layout& L,
                            const ImpliedQuotes& q, std::size_t n, double t_ee) {
    std::printf("\n  %s: drift de %s na simulacao PFE\n", label, L.spots[spot].name.c_str());
    std::printf("  %-34s %14s %14s\n", "", "PFE 97,5% max", "EE no meio");
    const char* names[] = {"r_dom - r_for (forward)", "zero (E[S(t)] = S0)", "mu historico estimado"};
    const PfeDrift modes[] = {PfeDrift::RateDifferential, PfeDrift::Zero, PfeDrift::Historical};
    for (int i = 0; i < 3; ++i) {
        std::vector<PfeDrift> d = {PfeDrift::Zero, PfeDrift::RateDifferential};  // padrão do demo
        d[spot] = modes[i];
        const TwoWayCalibration cal = calibrate_two_ways(h, L, q, d);
        const ExposureProfile e = exposure_profile(sw, cal.pfe, cal.xva, n, 7, 0.25);
        double ee = 0.0;
        for (std::size_t j = 0; j < e.t.size(); ++j)
            if (std::fabs(e.t[j] - t_ee) < 1e-9) ee = e.ee[j];
        std::printf("  %-34s %14.0f %14.0f\n", names[i], *std::max_element(e.pfe.begin(), e.pfe.end()), ee);
    }
}

static void show_pfe_drift(const History& h, const Layout& L, const ImpliedQuotes& q, const TwoWayCalibration& cal,
                           std::size_t n) {
    report::title("6. Quanto o drift muda o PFE (swaps par, via historica)");
    SwapDiUsd usd{0.0, 2.0, 0.0, 1e7, 0, true};
    usd.coupon = par_rate(usd, cal.xva);
    pfe_drift_table("DI x USD 2y", usd, 0, h, L, q, n, 1.0);
    SwapDiIpca ipca{0.0, 5.0, 0.0, 1e7, 1, true};
    ipca.coupon = par_rate(ipca, cal.xva);
    pfe_drift_table("DI x IPCA 5y", ipca, 1, h, L, q, n, 2.5);
    std::printf(
        "\n  Cambio: o drift historico tem erro padrao enorme (ver secao 2), entao \"zero\"\n"
        "  e \"forward\" sao as escolhas defensaveis, e elas dao exposicoes bem diferentes:\n"
        "  com drift zero o dolar nao compensa o DI acumulado, e o MtM de quem recebe\n"
        "  dolar escorrega para baixo.\n"
        "  IPCA: drift zero e absurdo (o indice para de subir enquanto o DI acumula), e a\n"
        "  exposicao de quem recebe IPCA some. Inflacao tem drift bem estimado: o forward\n"
        "  (DI - juro real = inflacao implicita) e o historico dao numeros proximos.\n");
}

// Call de dólar em BRL: paga N * max(S(T) - K, 0) em T. Só para mostrar vega:
// num swap (linear) a vega é zero no valor esperado e o MC só mostraria ruído.
struct FxCallBrl {
    double expiry = 1.0, strike = 5.5, notional = 1e6;
    std::size_t fx = 0;
    std::vector<double> dates() const { return {expiry}; }
    double maturity() const { return expiry; }
    template <class T>
    T payoff(const ScenarioCube<T>& c, std::size_t sim) const {
        const std::size_t j = c.step_of(expiry);
        return notional * aad::positive_part(c.spot(sim, j, fx) - strike) * c.discount(sim, j);
    }
};

static void show_vega(const TwoWayCalibration& cal, const ImpliedQuotes& q) {
    report::title("7. AAD no mercado XVA: vega por faixa de uma call de dolar 2y ATM-forward");
    const Market& m = cal.xva;
    FxCallBrl call;
    call.expiry = 2.0;
    call.strike = m.spots[0].spot * df0(m, 2, 2.0) / df0(m, 0, 2.0);
    call.notional = 1e6;
    XConfig cfg;
    cfg.n_paths = 200000;
    const auto r = xmc_aad(call, m, cfg);
    double vimp = 0.0;
    for (const auto& x : q.spots_of("USDBRL"))
        if (std::fabs(x.expiry - 2.0) < 1e-9) vimp = x.vol;
    const double sd = vimp * std::sqrt(2.0);
    const double F = call.strike;
    const double black = call.notional * df0(m, 0, 2.0) * F * (2.0 * aad::normal_cdf(0.5 * sd) - 1.0);
    std::printf("\n  Strike = forward = %.4f, N = 1MM USD\n", F);
    report::price("Black (vol implicita 2y)", black);
    report::price("MC (AAD)", r);
    std::printf("\n  %-26s %16s\n", "parametro", "BRL por 1 vol");
    double total = 0.0;
    for (std::size_t i = 0; i < r.names.size(); ++i)
        if (r.names[i].find("USDBRL vol") != std::string::npos) {
            std::printf("  %-26s %16.2f\n", r.names[i].c_str(), r.sensitivities[i] * 1e-2);
            total += r.sensitivities[i] * 1e-2;
        }
    std::printf("  %-26s %16.2f\n", "soma (vol paralela)", total);
    const double black_vega = call.notional * df0(m, 0, 2.0) * F * aad::normal_pdf(0.5 * sd) * std::sqrt(2.0) * 1e-2;
    std::printf("  %-26s %16.2f\n", "vega Black (1 vol impl.)", black_vega);
    std::printf(
        "\n  A faixa 2y+ tem vega zero: a opcao vence em 2y. As vegas sao em relacao a vol\n"
        "  de cada FAIXA do modelo, nao a vol implicita cotada. Elas ficam perto da vega\n"
        "  Black, mas nao iguais: parte da variancia vem dos juros. Levar para vega por\n"
        "  cotacao exige diferenciar o bootstrap (ver o exercicio em docs/conceitos/calibracao_e_medidas.md).\n");
}

int main(int argc, char** argv) {
    const std::size_t n = report::paths_from_args(argc, argv, 20000);
    const std::string dir = argc > 2 ? argv[2] : XVA_DATA_DIR;
    try {
        const History h = load_history(dir + "/market_history.csv");
        const ImpliedQuotes q = load_implied_quotes(dir + "/implied_vols_ilustrativo.csv");
        const Layout L = brl_layout();
        // PFE: drift zero no cambio, drift a termo (inflacao implicita) no IPCA. Ver secao 6.
        const TwoWayCalibration cal = calibrate_two_ways(h, L, q, {PfeDrift::Zero, PfeDrift::RateDifferential});

        show_today(h, cal.xva);
        show_historical(cal.hist, cal.xva);
        show_implied(q, cal);

        report::title("4. De onde veio cada parametro do mercado XVA");
        std::printf("\n");
        for (const auto& s : cal.sources) std::printf("  - %s\n", s.c_str());

        SwapDiPre pre{0.0, 3.0, 0.0, 1e7, true};
        pre.fixed_rate = par_rate(pre, cal.xva);
        SwapDiUsd usd{0.0, 2.0, 0.0, 1e7, 0, true};
        usd.coupon = par_rate(usd, cal.xva);
        SwapDiIpca ipca{0.0, 5.0, 0.0, 1e7, 1, true};
        ipca.coupon = par_rate(ipca, cal.xva);
        char t[160];
        std::snprintf(t, sizeof(t), "5a. Exposicao: DI x Pre 3y par (recebe %.2f%%), N = 10MM", 100 * pre.fixed_rate);
        show_profiles(t, pre, cal, n);
        std::snprintf(t, sizeof(t), "5b. Exposicao: DI x USD 2y par (recebe USD + %.2f%%), N = 10MM", 100 * usd.coupon);
        show_profiles(t, usd, cal, n);
        std::snprintf(t, sizeof(t), "5c. Exposicao: DI x IPCA 5y par (recebe IPCA + %.2f%%), N = 10MM", 100 * ipca.coupon);
        show_profiles(t, ipca, cal, n);

        show_pfe_drift(h, L, q, cal, n);
        show_vega(cal, q);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "erro: %s\n", e.what());
        return 1;
    }
    return 0;
}
