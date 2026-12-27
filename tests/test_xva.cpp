// Testes de crédito, netting set, CSA e XVA.
//
//   1. Curva de crédito: sobrevivência, spread zero <-> hazard, CDS (bootstrap reprecifica).
//   2. Trades em andamento (start < 0): MtM em t=0 e preço MC = fórmula fechada.
//   3. Netting set de um trade = exposure_profile antigo; CVA = cva() antigo.
//   4. EPE do DI x Pré contra a fórmula fechada do Hull-White; CVA idem.
//   5. Netting: trades opostos zeram a exposição; netting reduz EPE; sem netting = soma.
//   6. CSA: colateral perfeito zera a exposição; threshold infinito = sem CSA; MPOR e MTA.
//   7. FVA: com spread simétrico, FCA - FBA = s * V(0) * T (identidade de martingal).
//   8. Arquivo de spreads ilustrativo.
//   9. CSA por trade: grupos de colateral, CSA do trade substitui o do netting set.
//  10. Portfolio: CVA/DVA somam por netting set; o funding compensa entre eles.

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "qf/xasset/brl_swaps.hpp"
#include "qf/xasset/calibration.hpp"
#include "qf/xasset/credit.hpp"
#include "qf/xasset/engine.hpp"
#include "qf/xasset/example_market.hpp"
#include "qf/xasset/exposure.hpp"
#include "qf/xasset/netting.hpp"
#include "qf/xasset/xva.hpp"

#ifndef XVA_DATA_DIR
#define XVA_DATA_DIR "data"
#endif

using namespace qf::xa;

static int g_failures = 0;

static void check(bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? " OK  " : "FALHOU", what.c_str());
    if (!ok) ++g_failures;
}

static std::string fmt(const char* f, double a, double b) {
    char buf[256];
    std::snprintf(buf, sizeof(buf), f, a, b);
    return buf;
}

static NettingSet one_trade(const Instrument& i, const char* id = "T1") {
    NettingSet ns("NS", "CPTY", "CORP");
    ns.add_trade({id, "2026-11-27", "teste", i});
    return ns;
}

// ---------------------------------------------------------------------------
static void test_credit_curve() {
    std::printf("\nCurvas de credito\n");
    const CreditCurve f = CreditCurve::flat("F", 0.02, 0.4);
    check(std::fabs(f.survival(3.0) - std::exp(-0.06)) < 1e-15, "flat: Q(3) = exp(-3 lambda)");
    check(std::fabs(f.default_prob(1.0, 2.0) - (std::exp(-0.02) - std::exp(-0.04))) < 1e-15,
          "PD(1,2) = Q(1) - Q(2)");

    const std::vector<double> T{1, 2, 3, 5, 10}, s{0.0120, 0.0150, 0.0175, 0.0210, 0.0250};
    const CreditCurve z = credit_from_zero_spreads("Z", T, s, 0.4);
    double worst = 0.0;
    for (std::size_t i = 0; i < T.size(); ++i) worst = std::max(worst, std::fabs(z.zero_spread(T[i]) - s[i]));
    check(worst < 1e-14, fmt("spread zero -> hazard -> spread zero reproduz os vertices (max |dif| %.1e)", worst, 0));
    check(std::fabs(z.hazard(0.5) - 0.0120 / 0.6) < 1e-14, "1a faixa: lambda = s / LGD (triangulo de credito)");
    check(std::fabs(z.hazard(1.5) - (0.0150 * 2 - 0.0120) / 0.6) < 1e-14,
          "2a faixa: lambda = (s2 T2 - s1 T1) / (LGD (T2 - T1))  (hazard forward)");

    bool threw = false;
    try {
        credit_from_zero_spreads("NEG", {1, 2}, {0.03, 0.01}, 0.4);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "spread caindo rapido demais (300bp 1y, 100bp 2y) -> hazard negativo e recusado");

    const Market m = example_brl_market();
    const DiscountFn df = [&](double t) { return df0(m, 0, t); };
    const std::vector<double> cds{0.0090, 0.0110, 0.0130, 0.0160, 0.0190};
    const CreditCurve b = bootstrap_cds("CDS", T, cds, 0.4, df);
    worst = 0.0;
    for (std::size_t i = 0; i < T.size(); ++i) worst = std::max(worst, std::fabs(cds_par_spread(b, T[i], df) - cds[i]));
    check(worst < 1e-10, fmt("bootstrap de CDS reprecifica os 5 spreads par (max |dif| %.1e)", worst, 0));

    const CreditCurve flat_cds = bootstrap_cds("FLAT", {5.0}, {0.0150}, 0.4, df);
    const double tri = 0.0150 / 0.6;
    // A diferença (~1,6%) é o prêmio TRIMESTRAL pago no fim do período: com
    // DI a 14% o desconto de meio trimestre pesa (~(r + lambda) * Delta / 2).
    check(std::fabs(flat_cds.hazard(1.0) / tri - 1.0) < 0.03,
          fmt("CDS flat 150bp: lambda bootstrap %.5f vs triangulo s/LGD %.5f (< 3%%: premio trimestral)",
              flat_cds.hazard(1.0), tri));
}

// ---------------------------------------------------------------------------
static void test_seasoned() {
    std::printf("\nTrades em andamento (start < 0, com fixings)\n");
    const Market m = example_brl_market();
    const Pricer p(m);
    const auto c = simulate(m, {0.0, 3.0}, 0, 2, 1);
    SwapDiIpca ipca{-1.0, 3.0, 0.0700, 1e7, 1, true, 1.1450, m.spots[1].spot / 1.048};
    SwapDiUsd usd{-0.5, 1.5, 0.0550, 1e7, 0, false, 1.0710, 5.10};
    SwapDiPre pre{-2.0, 1.0, 0.1250, 1e7, true, 1.2900};
    auto run = [&](const char* name, const auto& sw) {
        const double a = pv_analytic(sw, m);
        const double v0 = sw.mtm(c, 0, 0, p);
        check(std::fabs(v0 - a) < 1e-6 * std::fabs(a) + 1e-6,
              std::string(name) + fmt(": MtM em t=0 %.2f = formula %.2f", v0, a));
        XConfig cfg;
        cfg.n_paths = 100000;
        const auto r = xmc_price(sw, m, cfg);
        check(std::fabs(r.price - a) < 4.0 * r.std_error,
              std::string(name) + fmt(": preco MC %.0f vs formula %.0f", r.price, a));
    };
    run("DI x IPCA (-1y, 3y)", ipca);
    run("DI x USD (-0.5y, 1.5y), paga USD", usd);
    run("DI x Pre (-2y, 1y)", pre);
}

// ---------------------------------------------------------------------------
static void test_consistency_with_exposure_profile() {
    std::printf("\nNetting set de 1 trade = exposure_profile do capitulo 5\n");
    const Market m = example_brl_market();
    const SwapDiUsd sw{0.0, 2.0, 0.0620, 1e7, 0, true};
    XvaConfig cfg;
    cfg.n_sims = 5000;
    cfg.seed = 7;
    const NettingSetProfile a = netting_set_profile(one_trade(sw), m, m, cfg);
    const ExposureProfile b = exposure_profile(sw, m, m, cfg.n_sims, cfg.seed, cfg.max_dt);
    double worst = 0.0;
    bool same = a.t.size() == b.t.size();
    for (std::size_t i = 0; same && i < a.t.size(); ++i) worst = std::max(worst, std::fabs(a.epe_disc[i] - b.epe_disc[i]));
    check(same && worst < 1e-6, fmt("mesma grade e mesma EPE descontada (max |dif| %.1e)", worst, 0));

    XvaInputs in{CreditCurve::flat("C", 0.02, 0.4), CreditCurve::flat("B", 0.0, 0.4), SpreadCurve(), SpreadCurve(),
                 false};
    const double c1 = compute_xva(a, in).cva, c2 = cva(b, 0.6, 0.02, sw.maturity);
    check(std::fabs(c1 - c2) < 1e-6, fmt("CVA %.4f = cva() antigo %.4f", c1, c2));
}

// ---------------------------------------------------------------------------
//  EPE*(t) = E[D(t) max(V(t),0)] do DI x Pré (recebe pré, start 0) no HW.
//  D(t) V(t) = N (A X - 1),  A = (1+K)^tau,  X = D(t) P(t,T) lognormal com
//  E[X] = P(0,T) e Var[ln X] = sigma^2 int_0^t B(T-u)^2 du.  Então
//  EPE* = N [A P(0,T) N(d1) - N(d2)],  d1 = (ln(A P(0,T)) + v/2)/sqrt(v).
static double epe_pre_hw(const Market& m, const SwapDiPre& s, double t) {
    const double a = m.rates[0].a, sg = m.rates[0].sigma, T = s.maturity;
    const double I = (t - 2.0 * (std::exp(-a * (T - t)) - std::exp(-a * T)) / a +
                      (std::exp(-2.0 * a * (T - t)) - std::exp(-2.0 * a * T)) / (2.0 * a)) /
                     (a * a);
    const double v = sg * sg * I;
    const double F = std::pow(1.0 + s.fixed_rate, s.tau()) * df0(m, 0, T);
    const double d1 = (std::log(F) + 0.5 * v) / std::sqrt(v);
    return s.notional * (F * aad::normal_cdf(d1) - aad::normal_cdf(d1 - std::sqrt(v)));
}

static void test_epe_analytic() {
    std::printf("\nEPE do DI x Pre contra a formula fechada do Hull-White (40k caminhos)\n");
    const Market m = example_brl_market();
    SwapDiPre sw{0.0, 3.0, 0.0, 1e7, true};
    sw.fixed_rate = par_rate(sw, m);
    XvaConfig cfg;
    cfg.n_sims = 40000;
    const NettingSetProfile e = netting_set_profile(one_trade(sw), m, m, cfg);
    double worst = 0.0;
    for (std::size_t i = 1; i < e.t.size(); ++i)
        worst = std::max(worst, std::fabs(e.epe_disc[i] / epe_pre_hw(m, sw, e.t[i]) - 1.0));
    check(worst < 0.03, fmt("EPE* MC / formula - 1 em todas as datas: max %.2f%%", 100 * worst, 0));

    const CreditCurve C = CreditCurve::flat("C", 0.03, 0.4);
    XvaInputs in{C, CreditCurve::flat("B", 0.0, 0.4), SpreadCurve(), SpreadCurve(), false};
    double ref = 0.0;
    for (std::size_t i = 0; i < e.t.size(); ++i) {
        const double t1 = i + 1 < e.t.size() ? e.t[i + 1] : sw.maturity;
        ref += C.lgd() * (i ? epe_pre_hw(m, sw, e.t[i]) : 0.0) * C.default_prob(e.t[i], t1);
    }
    const double mc = compute_xva(e, in).cva;
    check(std::fabs(mc / ref - 1.0) < 0.03, fmt("CVA MC %.0f vs formula %.0f (< 3%%)", mc, ref));
}

// ---------------------------------------------------------------------------
static void test_netting() {
    std::printf("\nNetting\n");
    const Market m = example_brl_market();
    XvaConfig cfg;
    cfg.n_sims = 5000;
    SwapDiPre r{0.0, 3.0, 0.1380, 1e7, true}, pay = r;
    pay.receive_fixed = false;
    NettingSet ns("NS", "C", "C");
    ns.add_trade({"R", "", "", r}).add_trade({"P", "", "", pay});
    const NettingSetProfile e = netting_set_profile(ns, m, m, cfg);
    double epe = 0.0, sa = 0.0;
    for (std::size_t i = 0; i < e.t.size(); ++i) epe = std::max(epe, e.epe_disc[i]), sa = std::max(sa, e.epe_disc_standalone[i]);
    check(epe < 1e-6 && sa > 1e5, fmt("recebe e paga o mesmo swap: EPE liquida %.1e, soma standalone %.0f", epe, sa));

    SwapDiUsd usd{0.0, 2.0, 0.0620, 1e7, 0, true};
    SwapDiIpca ipca{0.0, 5.0, 0.0750, 1e7, 1, false};
    NettingSet mix("MIX", "C", "C");
    mix.add_trade({"PRE", "", "", r}).add_trade({"USD", "", "", usd}).add_trade({"IPCA", "", "", ipca});
    const NettingSetProfile x = netting_set_profile(mix, m, m, cfg);
    bool le = true;
    for (std::size_t i = 0; i < x.t.size(); ++i) le = le && x.epe_disc[i] <= x.epe_disc_standalone[i] + 1e-9;
    check(le, "EPE liquida <= soma das EPEs standalone em todas as datas (max(a+b,0) <= max(a,0)+max(b,0))");

    mix.set_netting_enforceable(false);
    const NettingSetProfile y = netting_set_profile(mix, m, m, cfg);
    double worst = 0.0;
    for (std::size_t i = 0; i < y.t.size(); ++i) worst = std::max(worst, std::fabs(y.epe_disc[i] - y.epe_disc_standalone[i]));
    check(worst < 1e-6, "netting nao executavel: EPE = soma das standalone");

    double mv = 0.0;
    const double v0 = mix.pv_analytic(m);
    for (std::size_t i = 0; i < x.t.size() && x.t[i] < 2.0; ++i) mv = std::max(mv, std::fabs(x.mean_v_disc[i] - v0));
    check(mv < 0.02 * 1e7, fmt("E[D(t) V(t)] = V(0) = %.0f antes do 1o vencimento (max |dif| %.0f)", v0, mv));
}

// ---------------------------------------------------------------------------
static void test_csa() {
    std::printf("\nCSA\n");
    const Market m = example_brl_market();
    XvaConfig cfg;
    cfg.n_sims = 5000;
    cfg.max_dt = 1.0 / 12.0;
    const SwapDiUsd usd{0.0, 2.0, 0.0620, 1e7, 0, true};
    NettingSet ns = one_trade(usd);
    const NettingSetProfile none = netting_set_profile(ns, m, m, cfg);
    auto peak = [](const std::vector<double>& v) { return *std::max_element(v.begin(), v.end()); };

    Csa perfect;
    perfect.mpor_days = 0;
    ns.set_csa(perfect);
    const NettingSetProfile p = netting_set_profile(ns, m, m, cfg);
    check(peak(p.epe_disc) < 1e-6 && peak(p.ene_disc) < 1e-6 && peak(p.fund_pos_disc) < 1e-6,
          "TH = 0, MTA = 0, MPOR = 0: exposicao e funding zerados (C = V sempre)");

    Csa huge;
    huge.threshold_cpty = huge.threshold_own = 1e12;
    ns.set_csa(huge);
    const NettingSetProfile h = netting_set_profile(ns, m, m, cfg);
    double worst = 0.0;
    for (std::size_t i = 0; i < h.t.size(); ++i) worst = std::max(worst, std::fabs(h.epe_disc[i] - h.epe_disc_uncollat[i]));
    check(worst < 1e-6, "threshold infinito: EPE = EPE sem CSA (o colateral nunca e chamado)");

    Csa std10;  // 10 dias úteis
    ns.set_csa(std10);
    const NettingSetProfile s = netting_set_profile(ns, m, m, cfg);
    const double ratio = peak(s.epe_disc) / peak(none.epe_disc);
    check(ratio > 0.01 && ratio < 0.35,
          fmt("MPOR 10du: pico da EPE colateralizada = %.1f%% da sem CSA (~ sqrt(MPOR/T))", 100 * ratio, 0));

    Csa mta = std10;
    mta.mta_cpty = mta.mta_own = 3e5;
    ns.set_csa(mta);
    const NettingSetProfile t = netting_set_profile(ns, m, m, cfg);
    check(peak(t.epe_disc) > peak(s.epe_disc),
          fmt("MTA 300k aumenta a EPE: pico %.0f vs %.0f com MTA 0", peak(t.epe_disc), peak(s.epe_disc)));

    Csa th = std10;
    th.threshold_cpty = 5e5;
    ns.set_csa(th);
    const NettingSetProfile u = netting_set_profile(ns, m, m, cfg);
    check(peak(u.epe_disc) > peak(s.epe_disc) && peak(u.epe_disc) < peak(none.epe_disc),
          fmt("threshold 500k: pico %.0f entre o CSA cheio e o sem CSA (%.0f)", peak(u.epe_disc), peak(none.epe_disc)));

    Csa norehyp = std10;
    norehyp.rehypothecation = false;
    ns.set_csa(norehyp);
    const NettingSetProfile w = netting_set_profile(ns, m, m, cfg);
    check(peak(w.fund_pos_disc) > 5.0 * peak(s.fund_pos_disc),
          fmt("sem reuso do colateral: funding positivo %.0f vs %.0f com reuso", peak(w.fund_pos_disc),
              peak(s.fund_pos_disc)));
}

// ---------------------------------------------------------------------------
static void test_regressions() {
    std::printf("\nRegressoes\n");
    // (1) passo curtissimo na grade com reversao a media pequena: a covariancia
    //     em formula fechada cancelava e a Cholesky quebrava.
    Market m = example_brl_market();
    m.rates[0].a = 0.005;
    bool ok = true;
    for (double d : {1e-3, 1e-5, 1e-8}) {
        try {
            simulate(m, {0.0, 1.0, 1.0 + d, 2.0}, 0, 10, 1);
        } catch (const std::exception&) {
            ok = false;
        }
    }
    check(ok, "grade com passos de 1e-3, 1e-5 e 1e-8 anos (a = 0,005): Cholesky do passo OK");

    // (2) trade vencendo dentro do MPOR nao cria pico: o CVA com CSA converge na grade
    const Market e = example_brl_market();
    NettingSet ns("NS", "C", "C");
    ns.add_trade({"A", "", "", SwapDiUsd{0.0, 1.0, 0.0620, 1e7, 0, false}});
    ns.add_trade({"B", "", "", SwapDiPre{0.0, 3.0, 0.1380, 1e7, true}});
    ns.set_csa(Csa{});
    XvaInputs in{CreditCurve::flat("C", 0.03, 0.4), CreditCurve::flat("B", 0.0, 0.4), SpreadCurve(), SpreadCurve(),
                 false};
    XvaConfig c;
    c.n_sims = 4000;
    c.max_dt = 1.0 / 12.0;
    const double coarse = compute_xva(netting_set_profile(ns, e, e, c), in).cva;
    c.max_dt = 1.0 / 48.0;
    const double fine = compute_xva(netting_set_profile(ns, e, e, c), in).cva;
    check(std::fabs(coarse / fine - 1.0) < 0.10,
          fmt("CVA com CSA, trade vencendo no meio: grade 1/12y %.0f vs 1/48y %.0f (< 10%%)", coarse, fine));
}

// ---------------------------------------------------------------------------
static void test_fva_identity() {
    std::printf("\nFVA com spread simetrico\n");
    const Market m = example_brl_market();
    SwapDiPre sw{0.0, 3.0, 0.1500, 1e7, true};  // fora do mercado: V(0) > 0
    XvaConfig cfg;
    cfg.n_sims = 10000;
    cfg.max_dt = 1.0 / 12.0;
    const NettingSetProfile e = netting_set_profile(one_trade(sw), m, m, cfg);
    const double s = 0.01;
    XvaInputs in{CreditCurve::flat("C", 0.0, 0.4), CreditCurve::flat("B", 0.0, 0.4), SpreadCurve::flat("b", s),
                 SpreadCurve::flat("l", s), false};
    const XvaResult r = compute_xva(e, in);
    const double ref = s * pv_analytic(sw, m) * sw.maturity;
    check(std::fabs(r.fva() / ref - 1.0) < 0.02,
          fmt("FCA - FBA = %.0f vs s V(0) T = %.0f: sem assimetria o FVA e so o custo de carregar V(0)", r.fva(), ref));
}

// ---------------------------------------------------------------------------
static void test_credit_file() {
    std::printf("\nArquivo de spreads (data/credit_spreads_ilustrativo.csv)\n");
    const CreditQuotes q = load_credit_quotes(std::string(XVA_DATA_DIR) + "/credit_spreads_ilustrativo.csv");
    const Market m = example_brl_market();
    const DiscountFn df = [&](double t) { return df0(m, 0, t); };
    const CreditCurve a = q.curve("CORP_A"), b = q.curve("BANK_CDS", df);
    check(std::fabs(a.zero_spread(5.0) - 0.0210) < 1e-12, "CORP_A (ZERO): spread zero 5y = 210bp");
    check(std::fabs(cds_par_spread(b, 5.0, df) - 0.0160) < 1e-10, "BANK_CDS (CDS): bootstrap reprecifica 5y = 160bp");
    const SpreadCurve f = q.funding("FUND_BORROW");
    check(std::fabs(f.at(0.5) - 0.0050) < 1e-12 && std::fabs(f.at(1.5) - 0.0070) < 1e-12,
          "FUND_BORROW: 50bp na 1a faixa, forward (60*2 - 50)/1 = 70bp na 2a");
}


// ---------------------------------------------------------------------------
static double max_abs_diff(const std::vector<double>& a, const std::vector<double>& b) {
    if (a.size() != b.size()) return 1e300;
    double w = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) w = std::max(w, std::fabs(a[i] - b[i]));
    return w;
}
static double sum_of(const std::vector<double>& v) {
    double s = 0.0;
    for (double x : v) s += x;
    return s;
}

static void test_trade_csa() {
    std::printf("\nCSA por trade (grupos de colateral)\n");
    const Market m = example_brl_market();
    XvaConfig cfg;
    cfg.n_sims = 4000;
    cfg.max_dt = 1.0 / 12.0;
    const SwapDiUsd usd{0.0, 2.0, 0.0620, 1e7, 0, true};
    const SwapDiPre pre{0.0, 3.0, 0.1380, 1e7, true};
    Csa std10;

    NettingSet full("NS", "C", "C");
    full.add_trade({"USD", "", "", usd}).add_trade({"PRE", "", "", pre}).set_csa(std10);
    const NettingSetProfile pf = netting_set_profile(full, m, m, cfg);

    Csa shared = std10;
    shared.id = "CSA-2024";
    NettingSet same("NS", "C", "C");
    same.add_trade({"USD", "", "", usd, shared}).add_trade({"PRE", "", "", pre, shared});
    const NettingSetProfile ps = netting_set_profile(same, m, m, cfg);
    check(same.collateral_groups().size() == 1 && max_abs_diff(ps.epe_disc, pf.epe_disc) == 0.0,
          "os dois trades no mesmo CSA de trade (mesmo id) = CSA do netting set (um grupo, EPE identica)");

    NettingSet split("NS", "C", "C");
    split.add_trade({"USD", "", "", usd, std10}).add_trade({"PRE", "", "", pre, std10});
    const NettingSetProfile pv = netting_set_profile(split, m, m, cfg);
    check(split.collateral_groups().size() == 2 && max_abs_diff(pv.epe_disc, pf.epe_disc) < 1e-6,
          fmt("um CSA por trade com TH = MTA = 0: regra linear, igual ao CSA unico (max |dif| %.1e)",
              max_abs_diff(pv.epe_disc, pf.epe_disc), 0));

    Csa th = std10;
    th.threshold_cpty = th.threshold_own = 4e5;
    NettingSet one_th("NS", "C", "C"), two_th("NS", "C", "C");
    one_th.add_trade({"USD", "", "", usd}).add_trade({"PRE", "", "", pre}).set_csa(th);
    two_th.add_trade({"USD", "", "", usd, th}).add_trade({"PRE", "", "", pre, th});
    const double e1 = sum_of(netting_set_profile(one_th, m, m, cfg).epe_disc);
    const double e2 = sum_of(netting_set_profile(two_th, m, m, cfg).epe_disc);
    check(e1 < e2, fmt("threshold 400k: dois CSAs (dois thresholds) deixam mais exposicao que um (soma EPE %.0f vs %.0f)",
                       e2, e1));

    NettingSet none("NS", "C", "C"), partial("NS", "C", "C");
    none.add_trade({"USD", "", "", usd}).add_trade({"PRE", "", "", pre});
    partial.add_trade({"USD", "", "", usd, std10}).add_trade({"PRE", "", "", pre});
    const double en = sum_of(netting_set_profile(none, m, m, cfg).epe_disc);
    const double ep = sum_of(netting_set_profile(partial, m, m, cfg).epe_disc);
    const double ef = sum_of(pf.epe_disc);
    check(ef < ep && ep < en,
          fmt("so o USD com CSA: soma EPE %.0f, entre o CSA cheio (%.0f)", ep, ef) +
              fmt(" e o sem CSA (%.0f)", en, 0));

    Csa never = std10;
    never.threshold_cpty = never.threshold_own = 1e12;
    NettingSet over("NS", "C", "C");
    over.add_trade({"USD", "", "", usd, never}).add_trade({"PRE", "", "", pre}).set_csa(std10);
    NettingSet only_pre("NS", "C", "C");
    only_pre.add_trade({"USD", "", "", usd}).add_trade({"PRE", "", "", pre, std10});
    const double d = max_abs_diff(netting_set_profile(over, m, m, cfg).epe_disc,
                                  netting_set_profile(only_pre, m, m, cfg).epe_disc);
    check(d < 1e-6, "CSA do trade substitui o do netting set (USD com threshold infinito = USD sem colateral)");

    bool threw = false;
    try {
        Csa other = shared;
        other.threshold_cpty = 1e6;
        NettingSet bad("NS", "C", "C");
        bad.add_trade({"USD", "", "", usd, shared}).add_trade({"PRE", "", "", pre, other});
        bad.validate();
    } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "mesmo id de CSA com termos diferentes e recusado");

    threw = false;
    try {
        NettingSet bad("NS", "C", "C");
        bad.add_trade({"USD", "", "", usd}).set_collateral_balance("CSA-X", 1e5);
        bad.validate();
    } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "saldo de colateral para um grupo que nao existe e recusado");

    NettingSet bal("NS", "C", "C");
    bal.add_trade({"USD", "", "", usd, std10}).add_trade({"PRE", "", "", pre});
    bal.set_collateral_balance("trade:USD", 123.0);
    check(bal.collateral_groups().size() == 1 && bal.collateral_groups()[0].balance &&
              *bal.collateral_groups()[0].balance == 123.0,
          "grupo do CSA de trade sem id tem chave trade:<id> e recebe o saldo informado");
}

// ---------------------------------------------------------------------------
static void test_portfolio() {
    std::printf("\nPortfolio\n");
    const Market m = example_brl_market();
    XvaConfig cfg;
    cfg.n_sims = 4000;
    cfg.max_dt = 1.0 / 12.0;
    const SwapDiPre rec{0.0, 3.0, 0.1450, 1e7, true};
    SwapDiPre pay = rec;
    pay.receive_fixed = false;

    NettingSet a("NS-A", "Corp A", "CA"), b("NS-B", "Corp B", "CB");
    a.add_trade({"A1", "", "", rec});
    b.add_trade({"B1", "", "", pay});
    Portfolio pf("livro");
    pf.add(a).add(b);

    const PortfolioProfile pp = portfolio_profile(pf, m, m, cfg);
    const NettingSetProfile sa = netting_set_profile(a, m, m, cfg), sb = netting_set_profile(b, m, m, cfg);
    check(max_abs_diff(pp.at("NS-A").epe_disc, sa.epe_disc) == 0.0 &&
              max_abs_diff(pp.at("NS-B").ene_disc, sb.ene_disc) == 0.0,
          "mesmas datas -> mesmo cubo: o perfil de cada netting set no portfolio = o perfil isolado");

    PortfolioXvaInputs in;
    in.counterparties.emplace("CA", CreditCurve::flat("CA", 0.02, 0.4));
    in.counterparties.emplace("CB", CreditCurve::flat("CB", 0.03, 0.4));
    in.own = CreditCurve::flat("B", 0.01, 0.4);
    in.borrow = SpreadCurve::flat("b", 0.008);
    in.lend = SpreadCurve::flat("l", 0.002);
    const PortfolioXvaResult r = compute_portfolio_xva(pf, pp, in);
    const XvaResult xa = compute_xva(sa, XvaInputs{in.counterparties.at("CA"), in.own, in.borrow, in.lend, true});
    const XvaResult xb = compute_xva(sb, XvaInputs{in.counterparties.at("CB"), in.own, in.borrow, in.lend, true});
    check(std::fabs(r.cva - xa.cva - xb.cva) < 1e-9 && std::fabs(r.dva - xa.dva - xb.dva) < 1e-9,
          fmt("CVA e DVA somam por netting set: CVA %.0f = %.0f", r.cva, xa.cva) + fmt(" + %.0f", xb.cva, 0));
    check(r.fca < 1e-6 && r.fca_standalone > 1e3,
          fmt("swaps espelhados em contrapartes diferentes: FCA do portfolio %.1e, soma standalone %.0f", r.fca,
              r.fca_standalone));

    PortfolioXvaInputs ns_in = in;
    ns_in.funding = FundingNetting::NettingSet;
    const PortfolioXvaResult rn = compute_portfolio_xva(pf, pp, ns_in);
    check(rn.fca == rn.fca_standalone && rn.fba == rn.fba_standalone && rn.cva == r.cva,
          "FundingNetting::NettingSet: FVA = soma dos FVAs dos netting sets");

    // portfólio misto, sem pesos de sobrevivência: max(sum F) <= sum max(F) caminho a caminho
    NettingSet c("NS-C", "Corp C", "CA");
    c.add_trade({"C1", "", "", SwapDiUsd{0.0, 2.0, 0.0620, 1e7, 0, true}})
        .add_trade({"C2", "", "", SwapDiIpca{0.0, 5.0, 0.0750, 1e7, 1, false}});
    NettingSet d("NS-D", "Banco D", "CB");
    d.add_trade({"D1", "", "", SwapDiPre{0.0, 4.0, 0.1400, 1.5e7, false}}).set_csa(Csa{});
    Portfolio mix("misto");
    mix.add(c).add(d).add(a);
    PortfolioXvaInputs u = in;
    u.survival_weighting = false;
    const PortfolioXvaResult rm = compute_portfolio_xva(mix, portfolio_profile(mix, m, m, cfg), u);
    check(rm.fca <= rm.fca_standalone + 1e-9 && rm.fba <= rm.fba_standalone + 1e-9,
          fmt("FCA do portfolio %.0f <= soma standalone %.0f (o mesmo vale para o FBA)", rm.fca, rm.fca_standalone));

    Portfolio solo("solo");
    solo.add(c);
    const PortfolioXvaResult rs = compute_portfolio_xva(solo, portfolio_profile(solo, m, m, cfg), u);
    check(std::fabs(rs.fca - rs.fca_standalone) < 1e-9 && std::fabs(rs.fba - rs.fba_standalone) < 1e-9,
          "portfolio de um netting set (sem pesos de sobrevivencia): FVA do portfolio = FVA do netting set");

    bool t1 = false, t2 = false, t3 = false;
    try { Portfolio x; x.add(a).add(a); } catch (const std::invalid_argument&) { t1 = true; }
    try {
        NettingSet dup("NS-X", "X", "CA");
        dup.add_trade({"A1", "", "", rec});
        Portfolio x;
        x.add(a).add(dup);
    } catch (const std::invalid_argument&) { t2 = true; }
    try {
        PortfolioXvaInputs miss = in;
        miss.counterparties.erase("CB");
        compute_portfolio_xva(pf, pp, miss);
    } catch (const std::invalid_argument&) { t3 = true; }
    check(t1 && t2 && t3, "recusa netting set repetido, trade repetido entre netting sets e curva de credito faltando");
}

int main() {
    test_credit_curve();
    test_seasoned();
    test_consistency_with_exposure_profile();
    test_epe_analytic();
    test_netting();
    test_csa();
    test_regressions();
    test_fva_identity();
    test_credit_file();
    test_trade_csa();
    test_portfolio();
    std::printf("\n%s (%d falha%s)\n", g_failures ? "FALHOU" : "TUDO OK", g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
