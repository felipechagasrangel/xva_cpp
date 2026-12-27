// HJM multifator (PCA) x Hull-White: os argumentos medidos (docs/conceitos/hjm_multifator_vs_hull_white.md).
//
//   1. A PCA das forwards de DI e a correlação entre os tenors
//   2. O HW multifator markoviano: ajuste por exponenciais
//   3. Regras de drift: viés no nível (exato, sem Monte Carlo)
//   4. Descorrelação: CVA de um swap e de um netting set com hedge, 5 modelos
//   5. Custo: simulação x precificação, título ingênuo x somas acumuladas, RAM
//   6. Sensibilidades: CR01/FTP01 sem resimular; AAD x bump nas de mercado
//   7. Wrong-way risk: intensidade CIR++ ou gaussiana correlacionada com os juros
//
// Uso: demo_modelos [caminhos (20000)] [caminhos do teste de custo (200)]

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "qf/xasset/engine.hpp"
#include "qf/xasset/example_market.hpp"
#include "qf/xasset/hjm_mf.hpp"
#include "qf/xasset/wwr.hpp"

using namespace qf::xa;
using clk = std::chrono::steady_clock;

static void title(const char* t) {
    std::printf("\n==============================================================================\n");
    std::printf(" %s\n", t);
    std::printf("==============================================================================\n");
}

static double secs(clk::time_point a) { return std::chrono::duration<double>(clk::now() - a).count(); }


int main(int argc, char** argv) {
    const std::size_t n_paths = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 20000;
    const std::size_t n_cost = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 200;
    const double h = 1.0 / 12.0;
    const std::size_t M = 300;  // 25 anos mensais

    const History hist = load_history(std::string(XVA_DATA_DIR) + "/market_history.csv");
    const CurveColumns di = brl_layout().curves[0];
    const PcaResult pca = pca_forward_vols(hist, di, h, M);
    const ForwardVols v7 = pca.all, v3 = pca.all.first(3), v1 = v3.one_factor_same_vols();
    const Market mk = market_from_history(hist, hist.size() - 1, brl_layout());
    const std::vector<double> f0 = grid_forwards(mk, 0, h, M);

    // -------------------------------------------------------------------------
    title("1. PCA das variacoes mensais das forwards de DI (tenor fixo)");
    std::printf("  %zu variacoes mensais (%s a %s), forwards flat-forward entre os vertices\n", pca.n_obs,
                hist.dates.front().c_str(), hist.dates.back().c_str());
    std::printf("  variancia explicada:");
    for (std::size_t k = 0; k < pca.explained.size(); ++k) std::printf(" %.1f%%", 100 * pca.explained[k]);
    std::printf("\n\n  vol forward anualizada (bp/ano^0.5) por tenor:\n");
    const std::size_t td[] = {3, 12, 24, 60, 119, 240};
    const char* tn[] = {"3m", "1y", "2y", "5y", "10y", "20y"};
    std::printf("  %-14s", "");
    for (const char* s : tn) std::printf("%8s", s);
    std::printf("\n");
    for (std::size_t k = 0; k < 3; ++k) {
        std::printf("  fator %zu       ", k + 1);
        for (std::size_t d : td) std::printf("%8.0f", 1e4 * v3.s[k][d]);
        std::printf("\n");
    }
    std::printf("  %-14s", "total (3F)");
    for (std::size_t d : td) std::printf("%8.0f", 1e4 * v3.total(d));
    std::printf("\n");

    // -------------------------------------------------------------------------
    title("2. Hull-White multifator: cada fator da PCA como soma de exponenciais no tenor");
    const ExpVolFit fit3 = fit_exp_vols_search(v3, 3);
    const ExpVolFit fit1 = fit_exp_vols_search(v1, 1);
    std::printf("  HW 3F: reversoes a media b = %.2f, %.2f, %.2f   erro relativo na matriz de vol = %.1f%%\n",
                fit3.b[0], fit3.b[1], fit3.b[2], 100 * fit3.rel_err);
    std::printf("  HW 1F (na vol total): b = %.2f, sigma = %.0f bp   erro relativo = %.1f%%\n", fit1.b[0],
                1e4 * fit1.c[0][0], 100 * fit1.rel_err);
    std::printf("  (com 7 vertices a vol e em degraus; uma curva de 300 tenors suave se ajusta melhor)\n\n");
    const ForwardVols vfit = fit3.vols(M);
    std::printf("  correlacao instantanea entre forwards     dados(7F)  HJM 3F   HW 3F    1 fator\n");
    const std::size_t pairs[][2] = {{3, 119}, {12, 119}, {24, 119}, {60, 119}};
    const char* pn[] = {"3m x 10y", "1y x 10y", "2y x 10y", "5y x 10y"};
    for (std::size_t q = 0; q < 4; ++q)
        std::printf("    %-38s %8.3f %8.3f %8.3f %8.3f\n", pn[q], v7.corr(pairs[q][0], pairs[q][1]),
                    v3.corr(pairs[q][0], pairs[q][1]), vfit.corr(pairs[q][0], pairs[q][1]), 1.0);

    // -------------------------------------------------------------------------
    title("3. Regra do drift: E[1/B(T)]/P(0,T) - 1 em bp, conta exata (3F, mensal)");
    std::printf("  %-34s %8s %8s %8s %8s\n", "", "5y", "10y", "20y", "25y");
    for (DriftRule r : {DriftRule::Discrete, DriftRule::IntegralStart, DriftRule::IntegralMid, DriftRule::IntegralEnd}) {
        const auto b = hjm_level_bias_exact(v3, hjm_drift(v3, r));
        std::printf("  %-34s %8.2f %8.2f %8.2f %8.2f\n", drift_rule_name(r), 1e4 * b[59], 1e4 * b[119], 1e4 * b[239],
                    1e4 * b[298]);
    }
    std::printf("  (para comparar: o erro-padrao do Monte Carlo em 25y com 20 mil caminhos e da ordem de 10 bp)\n");

    // -------------------------------------------------------------------------
    title("4. Descorrelacao: EPE e CVA (lambda 2%, LGD 60%) nos 5 modelos");
    auto P0 = [&](std::size_t k) {
        double s = 0.0;
        for (std::size_t j = 0; j < k; ++j) s += f0[j];
        return std::exp(-h * s);
    };
    auto value0 = [&](const GridSwap& s) {  // valor hoje
        double v = 0.0;
        for (std::size_t c = 0; c < s.k.size(); ++c) v += s.a[c] * P0(s.k[c]);
        return s.sign * (v - s.notional);
    };
    auto dv01 = [&](const GridSwap& s) {  // |dV/dz| por 1 bp de deslocamento paralelo
        double v = 0.0;
        for (std::size_t c = 0; c < s.k.size(); ++c) v += s.a[c] * P0(s.k[c]) * s.k[c] * h;
        return 1e-4 * v;
    };
    auto par = [&](double T) { return std::pow(P0(static_cast<std::size_t>(std::llround(T / h))), -1.0 / T) - 1.0; };
    double lo = 0.01, hi = 0.40;  // taxa par do swap com cupons (bissecao)
    for (int it = 0; it < 100; ++it) {
        const double mid = 0.5 * (lo + hi);
        (value0(grid_coupon_swap(mid, 10.0, 1e7, true, h)) < 0.0 ? lo : hi) = mid;
    }
    const GridSwap cpn10 = grid_coupon_swap(0.5 * (lo + hi), 10.0, 1e7, true, h);
    const double nb = dv01(cpn10) / dv01(grid_bullet(par(10.0), 10.0, 1.0, false, h));
    const std::vector<std::vector<GridSwap>> ns{
        {grid_bullet(par(5.0), 5.0, 1e7, true, h)},
        {cpn10, grid_bullet(par(10.0), 10.0, nb, false, h)},
        {grid_bullet(par(1.0), 1.0, 5e7, true, h), grid_bullet(par(10.0), 10.0, 5e6, false, h)}};
    std::printf("  NS1: recebe pre 5y bullet, 10 MM (um trade so)\n");
    std::printf("  NS2: recebe pre 10y com cupons semestrais 10 MM, paga pre 10y bullet %.1f MM\n", nb / 1e6);
    std::printf("       (DV01 casado HOJE; o hedge e estatico e se desfaz: o bullet acumula CDI, o de cupons amortiza)\n");
    std::printf("  NS3: recebe pre 1y 50 MM, paga pre 10y 5 MM (DV01 casado so ate 1y; depois sobra o 10y)\n");
    std::printf("  %zu caminhos, mesmos numeros aleatorios em todos os modelos\n\n", n_paths);
    const HjmMusiela mA(f0, v3), mB(f0, v7), mC(f0, v1);
    const HwMarkov mD(f0, fit1), mE(f0, fit3);
    const std::vector<double> edges{1, 3, 5, 10}, lam(5, 0.02);
    const double lgd = 0.6;
    const char* names[] = {"HJM 3F (PCA)", "HJM 7F (PCA completa)", "HJM 1F (mesmas vols, corr 1)",
                           "HW 1F markoviano (b = 0: Ho-Lee)", "HW 3F markoviano (ajuste da PCA)"};
    std::vector<std::vector<NsExposure>> E(5);
    const auto t4 = clk::now();
    for (const auto& n : ns) {
        E[0].push_back(ns_exposure(mA, n, n_paths, 7));
        E[1].push_back(ns_exposure(mB, n, n_paths, 7));
        E[2].push_back(ns_exposure(mC, n, n_paths, 7));
        E[3].push_back(ns_exposure(mD, n, n_paths, 7));
        E[4].push_back(ns_exposure(mE, n, n_paths, 7));
    }
    const double tsim = secs(t4);
    std::printf("  CVA (BRL) e razao contra o HJM 3F:\n");
    auto cva_upto = [&](NsExposure e, std::size_t n) {  // só as datas t_0..t_{n-1}
        e.t.resize(n);
        e.epe.resize(n);
        return cva_from_profile(e, lgd, edges, lam, h);
    };
    std::printf("  %-34s %14s %14s %14s %16s\n", "modelo", "NS1", "NS2", "NS3", "NS3 ate 1y");
    for (std::size_t q = 0; q < 5; ++q) {
        std::printf("  %-34s", names[q]);
        for (std::size_t s = 0; s < 3; ++s) {
            const double c = cva_from_profile(E[q][s], lgd, edges, lam, h);
            std::printf(" %7.0f (%3.0f%%)", c, 100 * c / cva_from_profile(E[0][s], lgd, edges, lam, h));
        }
        const double u = cva_upto(E[q][2], 12);
        std::printf("   %6.0f (%3.0f%%)", u, 100 * u / cva_upto(E[0][2], 12));
        std::printf("\n");
    }
    std::printf("  (%.1f s para os 15 perfis)\n", tsim);
    const std::size_t ti[] = {3, 6, 11, 24, 60, 96};
    const char* tl[] = {"3m", "6m", "11m", "2y", "5y", "8y"};
    for (std::size_t s = 1; s < 3; ++s) {
        std::printf("\n  EPE* do NS%zu (mil BRL):\n  %-34s", s + 1, "");
        for (const char* l : tl) std::printf("%8s", l);
        std::printf("\n");
        for (std::size_t q = 0; q < 5; ++q) {
            std::printf("  %-34s", names[q]);
            for (std::size_t i : ti) std::printf("%8.1f", E[q][s].epe[i] / 1e3);
            std::printf("\n");
        }
    }
    const double tsim1 = tsim / 15.0;
    const NsExposure& ns2_work = E[0][1];

    // -------------------------------------------------------------------------
    title("5. Custo: simulacao x precificacao (25y mensal, 3 fatores, 1 thread)");
    std::vector<GridSwap> book;
    for (std::size_t q = 0; q < 100; ++q) {
        const double T = 1.0 + static_cast<double>(q % 25);
        book.push_back(grid_coupon_swap(0.13, T, 1e6, q % 2 == 0, h));
    }
    std::size_t flows = 0, bonds = 0;
    for (const auto& s : book) {
        flows += s.k.size();
        for (std::size_t c : s.k) bonds += c;  // o fluxo em t_c e precificado em t_0..t_{c-1}
    }
    std::printf("  carteira: 100 swaps pre com cupons semestrais x DI (1 a 25 anos), %zu fluxos;\n", flows);
    std::printf("  %zu titulos por caminho; %zu caminhos por medida\n\n", bonds, n_cost);
    const NsExposure cn = ns_exposure(mA, book, n_cost, 3, BondMode::Naive, true);
    const NsExposure cp = ns_exposure(mA, book, n_cost, 3, BondMode::Prefix, true);
    const NsExposure cm = ns_exposure(mE, book, n_cost, 3, BondMode::Prefix, true);
    auto line = [&](const char* name, const NsExposure& e) {
        const double k = 1000.0 / static_cast<double>(e.n_paths);
        std::printf("  %-40s %9.2f %9.2f %9.2f %7.0f%%\n", name, k * e.sim_seconds, k * (e.total_seconds - e.sim_seconds),
                    k * e.total_seconds, 100 * (1.0 - e.sim_seconds / e.total_seconds));
    };
    std::printf("  segundos por 1000 caminhos                 simulacao precificacao  total  %% precif.\n");
    line("HJM 3F, titulo somando forwards", cn);
    line("HJM 3F, somas acumuladas por data", cp);
    line("HW 3F markoviano (formula fechada)", cm);
    double dmax = 0.0;
    for (std::size_t i = 0; i < cp.epe.size(); ++i) dmax = std::max(dmax, std::fabs(cp.epe[i] - cn.epe[i]));
    std::printf("  (ingenuo e somas acumuladas dao o mesmo perfil: max |dif| na EPE* = %.1e BRL)\n", dmax);

    const double N = 5000, T = 300, J = 3, trades = 1000;
    std::printf("\n  RAM se o cubo for guardado (5000 caminhos x 300 datas mensais, 1 curva):\n");
    std::printf("    curva HJM inteira (300 forwards)         %8.2f GB\n", N * T * M * 8 / 1e9);
    std::printf("    estado do HW 3F (3 numeros)              %8.3f GB\n", N * T * J * 8 / 1e9);
    std::printf("    MtM por trade (1000 trades)              %8.2f GB\n", N * T * trades * 8 / 1e9);
    std::printf("    exposicao do netting set (para o PFE)    %8.3f GB\n", N * T * 8 / 1e9);
    std::printf("    caminho a caminho (por thread)           %8.1f KB\n", (M + 2.0 * T) * 8 / 1e3);

    // -------------------------------------------------------------------------
    title("6. Sensibilidades");
    std::printf("  (a) CR01 e FTP01 do NS2 (HJM 3F): credito e funding entram DEPOIS da simulacao\n");
    const std::vector<double> sb(5, 0.012), sl(5, 0.004);
    const auto t6 = clk::now();
    const double base_cva = cva_from_profile(ns2_work, lgd, edges, lam, h);
    const double base_fva = fva_from_profile(ns2_work, edges, sb, sl, lam, h);
    std::vector<double> cr01(5), ftp01(5);
    for (std::size_t b = 0; b < 5; ++b) {
        std::vector<double> l2 = lam;
        l2[b] += 1e-4 / lgd;  // +1 bp de spread de CDS: d lambda = 1bp / LGD
        cr01[b] = cva_from_profile(ns2_work, lgd, edges, l2, h) - base_cva;
        std::vector<double> sb2 = sb, sl2 = sl;
        sb2[b] += 1e-4;
        sl2[b] += 1e-4;
        ftp01[b] = fva_from_profile(ns2_work, edges, sb2, sl2, lam, h) - base_fva;
    }
    const double t_sens = secs(t6);
    std::printf("      faixa      0-1y     1-3y     3-5y    5-10y     10y+\n      CR01 ");
    for (double x : cr01) std::printf("%9.1f", x);
    std::printf("\n      FTP01");
    for (double x : ftp01) std::printf("%9.1f", x);
    std::printf("\n      CVA = %.0f, FVA = %.0f; as 10 sensibilidades levaram %.0f microssegundos,\n", base_cva, base_fva,
                1e6 * t_sens);
    std::printf("      contra %.2f s de UM perfil. Nao precisa de AAD nem de nova simulacao.\n\n",
                tsim1);

    std::printf("  (b) Sensibilidades de MERCADO (curvas, vols, cambio, correlacoes): AAD x bump\n");
    const Market ex = example_brl_market();
    SwapDiPre sw{0.0, 5.0, 0.0, 1e7, true};
    sw.fixed_rate = par_rate(sw, ex);
    XConfig cfg;
    cfg.n_paths = 20000;
    cfg.max_dt = 1.0 / 12.0;
    const auto tp = clk::now();
    const qf::McResult rp = xmc_price(sw, ex, cfg);
    const double s_price = secs(tp);
    const auto ta = clk::now();
    const qf::McResult ra = xmc_aad(sw, ex, cfg);
    const double s_aad = secs(ta);
    const auto tf = clk::now();
    const qf::McResult rf = xmc_fd(sw, ex, cfg);
    const double s_fd = secs(tf);
    double worst = 0.0;
    for (std::size_t i = 0; i < ra.sensitivities.size(); ++i)
        worst = std::max(worst, std::fabs(ra.sensitivities[i] - rf.sensitivities[i]) /
                                    std::max(1.0, std::fabs(rf.sensitivities[i])));
    std::printf("      DI x Pre 5y no gerador HW do projeto, 20 mil caminhos, %zu entradas\n", ra.names.size());
    std::printf("      so o preco                %7.2f s\n", s_price);
    std::printf("      AAD (todas)               %7.2f s   (%.1f x o preco)\n", s_aad, s_aad / s_price);
    std::printf("      bump central (todas)      %7.2f s   (%.0f x o preco = 2 x %zu + 1 rodadas)\n", s_fd,
                s_fd / s_price, ra.names.size());
    std::printf("      max diferenca relativa AAD x bump: %.1e   (preco %.0f)\n", worst, rp.price);
    std::printf("      Com 300 tenors x 3 fatores de vol + curvas, o bump vira milhares de rodadas;\n");
    std::printf("      o AAD continua em poucas vezes o preco.\n");

    // -------------------------------------------------------------------------
    title("7. Wrong-way risk: intensidade de default estocastica correlacionada com os juros");
    const std::size_t n7 = std::max<std::size_t>(1000, n_paths / 2);
    std::printf("  lambda = y + psi; psi reproduz a curva de mercado (hazard 2%%, LGD 60%%).\n");
    std::printf("  CIR++: kappa 0.5, theta = y0 = 1.5%%, sigma 0.08 (vol relativa ~65%%).\n");
    std::printf("  Gaussiana: kappa 0.5, sigma 0.98%% (a mesma vol absoluta no inicio).\n");
    std::printf("  rho = correlacao com o fator de NIVEL dos juros (rho > 0: credito piora quando o DI sobe).\n");
    std::printf("  Swaps pre 5y de 10 MM, HJM 3F, %zu caminhos.\n\n", n_paths);
    const auto Qm = [](double t) { return std::exp(-0.02 * t); };
    const std::vector<GridSwap> rec5{grid_bullet(par(5.0), 5.0, 1e7, true, h)};
    const std::vector<GridSwap> pay5{grid_bullet(par(5.0), 5.0, 1e7, false, h)};
    const double rhos[] = {-0.8, -0.4, 0.0, 0.4, 0.8};
    std::printf("  CVA com WWR / CVA independente     rho:");
    for (double r : rhos) std::printf("%8.1f", r);
    std::printf("\n");
    const auto t7 = clk::now();
    for (IntensityModel im : {IntensityModel::CirPP, IntensityModel::Gaussian}) {
        for (int side = 0; side < 2; ++side) {
            std::printf("  %-10s %-26s", intensity_name(im), side == 0 ? "recebe pre" : "paga pre");
            for (double r : rhos) {
                IntensitySpec is;
                is.model = im;
                is.sigma = im == IntensityModel::CirPP ? 0.08 : 0.08 * std::sqrt(0.015);
                is.rho = r;
                const WwrProfile w = ns_wwr_profile(mA, side == 0 ? rec5 : pay5, is, n7, 21);
                std::printf("%8.3f", wwr_cva(w, Qm, lgd) / independent_cva(w, Qm, lgd));
            }
            std::printf("\n");
        }
    }
    std::printf("  (%.1f s para os 20 perfis)\n", secs(t7));

    std::printf("\n  Quanto a vol do credito pesa (CIR++, recebe pre, rho = -0.8):\n");
    std::printf("    sigma do CIR   vol relativa   CVA WWR / indep\n");
    for (double sg : {0.04, 0.08, 0.12}) {
        IntensitySpec is;
        is.sigma = sg;
        is.rho = -0.8;
        const WwrProfile w = ns_wwr_profile(mA, rec5, is, n7, 21);
        std::printf("    %10.2f   %10.0f%%   %14.3f\n", sg, 100 * sg / std::sqrt(0.015),
                    wwr_cva(w, Qm, lgd) / independent_cva(w, Qm, lgd));
    }

    IntensitySpec isw;
    isw.rho = -0.8;
    const WwrProfile ww = ns_wwr_profile(mA, rec5, isw, n7, 21);
    std::printf("\n  EPE* condicional ao default (CIR++, recebe pre, rho = -0.8), mil BRL:\n");
    std::printf("    %-28s %8s %8s %8s %8s\n", "", "6m", "1y", "2y", "4y");
    const std::size_t dix[] = {6, 12, 24, 48};
    std::printf("    %-28s", "incondicional");
    for (std::size_t i : dix) std::printf("%8.1f", ww.epe[i] / 1e3);
    std::printf("\n    %-28s", "dado o default no mes");
    for (std::size_t i : dix) std::printf("%8.1f", conditional_epe(ww, Qm, i) / 1e3);
    std::printf("\n");

    std::printf("\n  CR01 com WWR (CIR++, recebe pre, rho = -0.8): psi absorve a curva de mercado,\n");
    std::printf("  entao o CR01 continua sem nova simulacao:\n      faixa      0-1y     1-3y     3-5y\n      CR01 ");
    const double cbase = wwr_cva(ww, Qm, lgd);
    for (int bk = 0; bk < 3; ++bk) {
        const double e0 = bk == 0 ? 0.0 : (bk == 1 ? 1.0 : 3.0), e1 = bk == 0 ? 1.0 : (bk == 1 ? 3.0 : 5.0);
        const double dl = 1e-4 / lgd;
        auto Qb = [&](double t) {  // hazard + dl na faixa [e0, e1)
            return std::exp(-0.02 * t - dl * std::max(0.0, std::min(t, e1) - e0));
        };
        std::printf("%9.1f", wwr_cva(ww, Qb, lgd) - cbase);
    }
    std::printf("\n      (CVA com WWR = %.0f; sem WWR = %.0f)\n", cbase, independent_cva(ww, Qm, lgd));
    return 0;
}
