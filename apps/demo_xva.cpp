// CVA e FVA de um netting set com dados reais de mercado.
//
//   1. Curvas de crédito: spread -> hazard -> sobrevivência e PD
//   2. O netting set: trades (alguns em andamento, com fixings da série histórica)
//   3. Perfil de exposição sem CSA (via XVA e via PFE)
//   4. CVA, DVA, FCA, FBA em vários cenários de CSA
//   5. Onde o CVA nasce (contribuição por ano)
//   6. Discretização no tempo
//   7. Sensibilidade a spreads (sem resimular: a exposição não depende do crédito)
//   8. Portfólio: vários netting sets, CSA do netting set e CSA de trade; FVA no líquido
//
// Uso: demo_xva [n_sims] [pasta de dados]

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "qf/xasset/calibration.hpp"
#include "qf/xasset/credit.hpp"
#include "qf/xasset/data.hpp"
#include "qf/xasset/netting.hpp"
#include "qf/xasset/xva.hpp"
#include "report.hpp"

#ifndef XVA_DATA_DIR
#define XVA_DATA_DIR "data"
#endif

using namespace qf::xa;

namespace {

// ---- fixings tirados da série histórica ------------------------------------
struct Fixings {
    double t0;        // data de início em anos (negativa: no passado)
    double cdi;       // fator CDI de t0 até hoje
    double ptax, ipca;  // PTAX e número-índice IPCA em t0
    double pre(const History& h, std::size_t r, const char* col) const { return h.at(r, col); }
};

std::size_t row_of(const History& h, const std::string& yyyy_mm) {
    for (std::size_t i = 0; i < h.size(); ++i)
        if (h.dates[i].rfind(yyyy_mm, 0) == 0) return i;
    throw std::invalid_argument("sem data " + yyyy_mm + " na serie");
}

Fixings fixings_at(const History& h, std::size_t r) {
    const std::size_t last = h.size() - 1;
    Fixings f;
    f.t0 = -static_cast<double>(iso_to_days(h.dates[last]) - iso_to_days(h.dates[r])) / 365.25;
    f.cdi = 1.0;
    // CDI mensal: a taxa do fim do mês anterior rende no mês seguinte (aproximação)
    for (std::size_t i = r + 1; i <= last; ++i) f.cdi *= std::pow(1.0 + h.at(i - 1, "CDI"), h.dt(i));
    f.ptax = h.at(r, "PTAX");
    f.ipca = h.at(r, "IPCA_IDX");
    return f;
}

std::string pct(double x) {
    char b[32];
    std::snprintf(b, sizeof(b), "%.2f%%", 100 * x);
    return b;
}

// ---------------------------------------------------------------------------
void show_credit(const CreditCurve& c, const char* how) {
    std::printf("\n  %s (%s), recuperacao %.0f%%\n", c.name().c_str(), how, 100 * c.recovery());
    std::printf("  %7s %12s %12s %12s %14s %14s\n", "prazo", "spread zero", "lambda", "Q(T)", "PD acum.(T)",
                "PD no ano");
    for (double T : {0.5, 1.0, 2.0, 3.0, 4.0, 5.0, 7.0, 10.0})
        std::printf("  %6.1fy %11.0fbp %11.2f%% %11.2f%% %13.2f%% %13.2f%%\n", T, 1e4 * c.zero_spread(T),
                    100 * c.hazard(T - 1e-9), 100 * c.survival(T), 100 * c.default_prob(T),
                    100 * c.default_prob(std::max(0.0, T - 1.0), T));
}

void show_trades(const NettingSet& ns, const Market& m) {
    std::printf("\n  Netting set %s, contraparte %s (curva %s), %zu trades, nocional bruto %.0f MM\n",
                ns.id().c_str(), ns.counterparty().c_str(), ns.credit_curve().c_str(), ns.trades().size(),
                ns.gross_notional() / 1e6);
    std::printf("\n  %-6s %-10s %-11s %-11s %8s %8s %8s %9s %14s\n", "id", "tipo", "direcao", "inicio", "t0", "T",
                "N (MM)", "taxa", "MtM hoje");
    for (const auto& t : ns.trades())
        std::printf("  %-6s %-10s %-11s %-11s %8.2f %8.2f %8.1f %9s %14.0f\n", t.id.c_str(), t.type().c_str(),
                    t.direction().c_str(), t.trade_date.c_str(), t.start(), t.maturity(), t.notional() / 1e6,
                    pct(t.fixed_rate()).c_str(), t.pv_analytic(m));
    std::printf("  %-77s %14.0f\n", "MtM liquido V(0)", ns.pv_analytic(m));
}

void show_profile(const NettingSetProfile& xva, const NettingSetProfile& pfe) {
    std::printf("\n  %6s | %12s %12s | %12s %12s %12s | %12s\n", "t", "EE (PFE)", "PFE 97,5%", "EPE*", "ENE*",
                "EPE* s/ net", "E[D V]");
    for (std::size_t i = 0; i < xva.t.size(); i += 2)
        std::printf("  %6.2f | %12.0f %12.0f | %12.0f %12.0f %12.0f | %12.0f\n", xva.t[i], pfe.ee[i], pfe.pfe[i],
                    xva.epe_disc[i], xva.ene_disc[i], xva.epe_disc_standalone[i], xva.mean_v_disc[i]);
    std::printf(
        "\n  EE e PFE: simulacao na medida real (vols historicas). EPE*, ENE*: neutra ao risco,\n"
        "  descontadas (E[D(t) max(V,0)] e -E[D(t) min(V,0)]). 's/ net' = soma das EPEs de cada\n"
        "  trade isolado. E[D V] fica em V(0) ate o 1o vencimento (teste de martingal).\n");
}

void xva_row(const char* name, const XvaResult& r) {
    std::printf("  %-30s %10.0f %10.0f %10.0f %10.0f %10.0f %11.0f\n", name, r.cva, r.dva, r.fca, r.fba, r.fva(),
                r.total());
}
void xva_header() {
    std::printf("\n  %-30s %10s %10s %10s %10s %10s %11s\n", "cenario", "CVA", "DVA", "FCA", "FBA", "FVA",
                "total");
}

}  // namespace

int main(int argc, char** argv) {
    const std::size_t n = report::paths_from_args(argc, argv, 10000);
    const std::string dir = argc > 2 ? argv[2] : XVA_DATA_DIR;
    try {
        const History h = load_history(dir + "/market_history.csv");
        const ImpliedQuotes q = load_implied_quotes(dir + "/implied_vols_ilustrativo.csv");
        const Layout L = brl_layout();
        const TwoWayCalibration cal = calibrate_two_ways(h, L, q, {PfeDrift::Zero, PfeDrift::RateDifferential});
        const Market& m = cal.xva;
        const CreditQuotes cq = load_credit_quotes(dir + "/credit_spreads_ilustrativo.csv");
        const DiscountFn df = [&](double t) { return df0(m, 0, t); };

        // ---- 1. crédito -----------------------------------------------------
        report::title("1. Curvas de credito (spreads ILUSTRATIVOS, data/credit_spreads_ilustrativo.csv)");
        const CreditCurve cpty = cq.curve("CORP_A");
        const CreditCurve own = cq.curve("OWN");
        const CreditCurve bank = cq.curve("BANK_CDS", df);
        show_credit(cpty, "spread zero de debenture -> triangulo");
        show_credit(own, "nosso spread zero");
        show_credit(bank, "CDS par -> bootstrap com a curva DI");
        const SpreadCurve borrow = cq.funding("FUND_BORROW"), lend = cq.funding("FUND_LEND");
        std::printf("\n  Funding (spread instantaneo sobre o CDI): captacao");
        for (double t : {0.5, 1.5, 2.5, 4.0, 7.0}) std::printf("  %.1fy %.0fbp", t, 1e4 * borrow.at(t));
        std::printf("\n  aplicacao: %.0fbp (o caixa excedente rende CDI)\n", 1e4 * lend.at(1.0));

        // ---- 2. netting set -------------------------------------------------
        report::title("2. Netting set: trades com fixings tirados da serie historica");
        const Fixings f1 = fixings_at(h, row_of(h, "2024-11")), f2 = fixings_at(h, row_of(h, "2025-11")),
                      f3 = fixings_at(h, row_of(h, "2024-05")), f5 = fixings_at(h, row_of(h, "2026-05"));
        const std::size_t r1 = row_of(h, "2024-11"), r2 = row_of(h, "2025-11"), r3 = row_of(h, "2024-05");

        NettingSet ns("NS-001", "Corp A S.A.", "CORP_A");
        // T1: recebe pré 4y desde nov/24, taxa = DI 3y daquela data (aprox. da par de 4y)
        ns.add_trade({"T1", h.dates[r1], "rates", SwapDiPre{f1.t0, f1.t0 + 4.0, h.at(r1, "PRE_3"), 2e7, true, f1.cdi}});
        // T2: recebe USD 2y desde nov/25 (a contraparte faz hedge de divida em dolar conosco)
        ns.add_trade({"T2", h.dates[r2], "fx",
                      SwapDiUsd{f2.t0, f2.t0 + 2.0, h.at(r2, "USD_2"), 1.5e7, 0, true, f2.cdi, f2.ptax}});
        // T3: paga IPCA 5y desde mai/24
        ns.add_trade({"T3", h.dates[r3], "inflacao",
                      SwapDiIpca{f3.t0, f3.t0 + 5.0, h.at(r3, "REAL_5"), 1e7, 1, false, f3.cdi, f3.ipca}});
        // T4: paga pré 3y, fechado hoje na taxa par
        SwapDiPre t4{0.0, 3.0, 0.0, 1e7, false};
        t4.fixed_rate = par_rate(t4, m);
        ns.add_trade({"T4", h.dates.back(), "rates", t4});
        // T5: paga USD 1y desde mai/26
        ns.add_trade({"T5", h.dates[row_of(h, "2026-05")], "fx",
                      SwapDiUsd{f5.t0, f5.t0 + 1.0, 0.0470, 8e6, 0, false, f5.cdi, f5.ptax}});
        show_trades(ns, m);
        std::printf(
            "\n  t0 < 0: o trade ja comecou. O que aconteceu entre t0 e hoje e DADO (fator CDI\n"
            "  acumulado, PTAX e IPCA da data de inicio); so o futuro e simulado.\n");

        XvaConfig cfg;
        cfg.n_sims = n;
        cfg.max_dt = 1.0 / 12.0;
        const XvaInputs in{cpty, own, borrow, lend, true};

        // ---- 3. exposição ---------------------------------------------------
        report::title("3. Perfil de exposicao do netting set, sem CSA");
        const NettingSetProfile e_xva = netting_set_profile(ns, m, m, cfg);
        const NettingSetProfile e_pfe = netting_set_profile(ns, cal.pfe, m, cfg);
        show_profile(e_xva, e_pfe);

        // ---- 4. XVA por cenário de CSA -------------------------------------
        report::title("4. XVA (BRL) por cenario de CSA. Total = CVA - DVA + FCA - FBA");
        xva_header();
        const XvaResult x_none = compute_xva(e_xva, in);
        xva_row("sem CSA", x_none);

        NettingSet nn = ns;
        nn.set_netting_enforceable(false);
        xva_row("sem CSA e sem netting", compute_xva(netting_set_profile(nn, m, m, cfg), in));

        Csa full;  // TH 0, MTA 0, MPOR 10du, com reuso
        NettingSet c1 = ns;
        c1.set_csa(full);
        const NettingSetProfile e_full = netting_set_profile(c1, m, m, cfg);
        xva_row("CSA TH 0, MTA 0, MPOR 10du", compute_xva(e_full, in));

        Csa mta = full;
        mta.mta_cpty = mta.mta_own = 5e5;
        mta.rounding = 1e5;
        NettingSet c2 = ns;
        c2.set_csa(mta);
        xva_row("  + MTA 500k, rounding 100k", compute_xva(netting_set_profile(c2, m, m, cfg), in));

        Csa th = full;
        th.threshold_cpty = th.threshold_own = 2e6;
        NettingSet c3 = ns;
        c3.set_csa(th);
        xva_row("CSA TH 2MM (os dois lados)", compute_xva(netting_set_profile(c3, m, m, cfg), in));

        Csa asym = full;
        asym.threshold_cpty = 5e6;  // contraparte só entrega acima de 5MM; nós entregamos tudo
        NettingSet c4 = ns;
        c4.set_csa(asym);
        xva_row("CSA assimetrico (TH cpty 5MM)", compute_xva(netting_set_profile(c4, m, m, cfg), in));

        Csa mpor20 = full;
        mpor20.mpor_days = 20;
        NettingSet c5 = ns;
        c5.set_csa(mpor20);
        xva_row("CSA MPOR 20du", compute_xva(netting_set_profile(c5, m, m, cfg), in));

        Csa nore = full;
        nore.rehypothecation = false;
        NettingSet c6 = ns;
        c6.set_csa(nore);
        xva_row("CSA sem reuso do colateral", compute_xva(netting_set_profile(c6, m, m, cfg), in));

        XvaInputs uni = in;
        uni.survival_weighting = false;
        xva_row("sem CSA, sem ponderar Q", compute_xva(e_xva, uni));

        std::printf(
            "\n  V(0) = %.0f. CVA: perda esperada pelo default da contraparte. DVA: o espelho\n"
            "  (o nosso default). FCA: custo de captar o que o netting set consome de caixa.\n"
            "  FBA: beneficio do caixa que ele gera (zero aqui: aplicacao a CDI + 0).\n"
            "  'sem ponderar Q': CVA unilateral classico, sem o fator de sobrevivencia proprio.\n",
            e_xva.v0);

        // ---- 5. onde o CVA nasce -------------------------------------------
        report::title("5. Onde o CVA nasce: contribuicao por ano (sem CSA)");
        std::printf("\n  %-10s %12s %12s %12s %12s\n", "faixa", "EPE* media", "PD na faixa", "CVA", "FCA");
        for (int y = 0; y < static_cast<int>(std::ceil(e_xva.maturity)); ++y) {
            double cv = 0.0, fc = 0.0, epe = 0.0;
            int k = 0;
            for (std::size_t i = 0; i < x_none.t.size(); ++i)
                if (x_none.t[i] >= y && x_none.t[i] < y + 1) cv += x_none.cva_i[i], fc += x_none.fca_i[i],
                                                                epe += e_xva.epe_disc[i], ++k;
            std::printf("  %3d-%-6d %12.0f %11.2f%% %12.0f %12.0f\n", y, y + 1, k ? epe / k : 0.0,
                        100 * cpty.default_prob(y, std::min<double>(y + 1, e_xva.maturity)), cv, fc);
        }

        // ---- 6. discretização -----------------------------------------------
        report::title("6. Discretizacao no tempo: a soma usa a EPE no inicio de cada intervalo");
        std::printf("\n  %-10s %12s %12s %16s\n", "max_dt", "CVA s/ CSA", "FCA s/ CSA", "CVA CSA 10du");
        for (double dt : {0.5, 0.25, 1.0 / 12.0, 1.0 / 24.0}) {
            XvaConfig c = cfg;
            c.max_dt = dt;
            const XvaResult a = compute_xva(netting_set_profile(ns, m, m, c), in);
            const XvaResult b = compute_xva(netting_set_profile(c1, m, m, c), in);
            std::printf("  %-10.4f %12.0f %12.0f %16.0f\n", dt, a.cva, a.fca, b.cva);
        }
        std::printf(
            "\n  Sem CSA o CVA converge rapido. Com CSA a grade e TAMBEM a frequencia das\n"
            "  chamadas de margem no modelo (o MTA e aplicado so nas datas da grade): ver docs/conceitos/credito_csa_xva.md.\n");

        // ---- 7. sensibilidades ---------------------------------------------
        report::title("7. Sensibilidade ao credito (+10bp paralelo; a exposicao nao muda)");
        auto bumped = [&](const char* name, double bp) {
            const auto qs = cq.of(name);
            std::vector<double> t, s;
            for (const auto& x : qs) t.push_back(x.tenor), s.push_back(x.spread + bp * 1e-4);
            return credit_from_zero_spreads(name, t, s, qs[0].recovery);
        };
        XvaInputs up_c = in, up_b = in;
        up_c.counterparty = bumped("CORP_A", 10.0);
        up_b.own = bumped("OWN", 10.0);
        const XvaResult rc = compute_xva(e_xva, up_c), rb = compute_xva(e_xva, up_b);
        std::printf("\n  %-34s %10s %10s %10s\n", "", "dCVA", "dDVA", "dFVA");
        std::printf("  %-34s %10.0f %10.0f %10.0f\n", "spread da contraparte +10bp", rc.cva - x_none.cva,
                    rc.dva - x_none.dva, rc.fva() - x_none.fva());
        std::printf("  %-34s %10.0f %10.0f %10.0f\n", "nosso spread +10bp", rb.cva - x_none.cva, rb.dva - x_none.dva,
                    rb.fva() - x_none.fva());
        std::printf(
            "\n  Nosso spread maior AUMENTA o DVA (beneficio) e reduz o CVA (pela ponderacao Q_B).\n"
            "  E o paradoxo do DVA: piorar de credito 'gera lucro'. Ver docs/conceitos/credito_csa_xva.md.\n");

        // ---- 8. portfólio ---------------------------------------------------
        report::title("8. Portfolio: tres netting sets, CSA do netting set e CSA de trade");
        // NS-002: banco, CSA cheio no netting set; o USD foi fechado num CSA novo
        // (id CSA-2025, threshold 1MM) e fica num grupo de colateral próprio.
        NettingSet ns2("NS-002", "Banco X", "BANK_CDS");
        SwapDiPre b1{0.0, 5.0, 0.0, 3e7, true};
        b1.fixed_rate = par_rate(b1, m) + 0.0010;
        SwapDiUsd b2{0.0, 2.0, 0.0, 2e7, 0, false};
        b2.coupon = par_rate(b2, m);
        Csa csa_novo = full;
        csa_novo.id = "CSA-2025";
        csa_novo.threshold_cpty = csa_novo.threshold_own = 1e6;
        ns2.add_trade({"B1", h.dates.back(), "rates", b1});
        ns2.add_trade({"B2", h.dates.back(), "fx", b2, csa_novo});
        ns2.set_csa(full);
        // NS-003: outra empresa, sem CSA; usa a mesma curva proxy da Corp A
        NettingSet ns3("NS-003", "Corp B Ltda.", "CORP_A");
        SwapDiIpca c1t{0.0, 6.0, 0.0, 1.2e7, 1, true};
        c1t.coupon = par_rate(c1t, m) - 0.0020;
        ns3.add_trade({"C1", h.dates.back(), "inflacao", c1t});

        Portfolio book("Livro de derivativos BRL");
        book.add(ns).add(ns2).add(ns3);
        PortfolioXvaInputs pin;
        pin.counterparties.emplace("CORP_A", cpty);
        pin.counterparties.emplace("BANK_CDS", bank);
        pin.own = own;
        pin.borrow = borrow;
        pin.lend = lend;
        const PortfolioProfile pp = portfolio_profile(book, m, m, cfg);
        const PortfolioXvaResult pr = compute_portfolio_xva(book, pp, pin);

        std::printf("\n  %s: %zu netting sets, %zu trades, nocional bruto %.0f MM, V(0) %.0f\n", book.name().c_str(),
                    book.size(), book.n_trades(), book.gross_notional() / 1e6, pr.v0);
        for (const auto& x : book.netting_sets()) {
            std::printf("\n  %s (%s, curva %s)\n", x.id().c_str(), x.counterparty().c_str(),
                        x.credit_curve().c_str());
            const auto groups = x.collateral_groups();
            for (const auto& t : x.trades()) {
                std::string g = "sem colateral";
                for (const auto& gr : groups)
                    for (std::size_t k : gr.trades)
                        if (x.trades()[k].id == t.id) g = gr.key + " (TH " + std::to_string(int(gr.csa.threshold_cpty / 1e3)) + "k)";
                std::printf("    %-4s %-10s %-11s %6.1f MM  T=%4.1f  %-28s MtM %12.0f\n", t.id.c_str(),
                            t.type().c_str(), t.direction().c_str(), t.notional() / 1e6, t.maturity(), g.c_str(),
                            t.pv_analytic(m));
            }
        }

        std::printf("\n  %-10s %12s %10s %10s %12s %12s\n", "netting set", "V(0)", "CVA", "DVA", "FCA isolado",
                    "FBA isolado");
        for (std::size_t j = 0; j < pr.ids.size(); ++j) {
            const XvaResult& x = pr.by_set[j];
            std::printf("  %-10s %12.0f %10.0f %10.0f %12.0f %12.0f\n", pr.ids[j].c_str(), x.v0, x.cva, x.dva, x.fca,
                        x.fba);
        }
        std::printf("  %-10s %12.0f %10.0f %10.0f %12.0f %12.0f\n", "soma", pr.v0, pr.cva, pr.dva, pr.fca_standalone,
                    pr.fba_standalone);
        std::printf(
            "\n  Funding do portfolio (a tesouraria capta o liquido do livro):\n"
            "    FVA somando os netting sets   %10.0f\n"
            "    FVA no liquido do portfolio   %10.0f   (FCA %.0f, FBA %.0f)\n"
            "    beneficio da compensacao      %10.0f\n"
            "\n  XVA do portfolio: CVA %.0f - DVA %.0f + FVA %.0f = %.0f;  valor ajustado %.0f\n",
            pr.fva_standalone(), pr.fva(), pr.fca, pr.fba, pr.funding_netting_benefit(), pr.cva, pr.dva, pr.fva(),
            pr.total(), pr.adjusted_value());
        std::printf(
            "\n  CVA e DVA somam (cada netting set tem o seu evento de default). O FVA nao:\n"
            "  o caixa que um netting set libera financia o que outro consome. O FVA no\n"
            "  liquido usa so Q_B(t); o isolado usa Q_C Q_B (ver docs/conceitos/credito_csa_xva.md, secao 9.5).\n");

        // de onde vem o CVA do NS-002: o B2 no CSA com threshold de 1MM
        const XvaInputs in_bank{bank, own, borrow, lend, true};
        NettingSet b_main("NS-002", "Banco X", "BANK_CDS"), b_only1("NS-002", "Banco X", "BANK_CDS");
        b_main.add_trade({"B1", "", "", b1}).add_trade({"B2", "", "", b2}).set_csa(full);
        b_only1.add_trade({"B1", "", "", b1}).set_csa(full);
        std::printf(
            "\n  NS-002: CVA %.0f com o B2 no CSA-2025 (TH 1MM); %.0f com o B2 no CSA principal\n"
            "  (TH 0); %.0f so com o B1. O threshold do CSA de trade e o que sobra de risco.\n",
            pr.at("NS-002").cva, compute_xva(netting_set_profile(b_main, m, m, cfg), in_bank).cva,
            compute_xva(netting_set_profile(b_only1, m, m, cfg), in_bank).cva);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "erro: %s\n", e.what());
        return 1;
    }
    return 0;
}
