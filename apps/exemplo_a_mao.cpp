// O XVA inteiro em 4 cenários e 3 datas: a conta que dá para refazer numa planilha.
//
// Acompanha docs/conceitos/exemplo_a_mao.md. Cada passo imprime a tabela do capítulo;
// o último compara as contas feitas aqui, à mão, com a biblioteca
// (compute_xva / compute_portfolio_xva). Sai com código 1 se não baterem, e
// por isso roda também no ctest ("exemplo").
//
// Valores em MIL reais. Para manter a conta curta:
//   - os cenários são dados (em vez de simulados), todos com probabilidade 1/4;
//   - o desconto D(t) é o mesmo em todos os cenários (no MC ele é aleatório).

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "qf/xasset/credit.hpp"
#include "qf/xasset/netting.hpp"
#include "qf/xasset/xva.hpp"

using namespace qf::xa;

namespace {

constexpr int S = 4;  // cenários
constexpr int N = 3;  // datas de exposição t = 0, 1, 2 (o vencimento é T = 3)
const double ts[N] = {0.0, 1.0, 2.0};
const double T = 3.0;
const double D[N] = {1.0, 0.90, 0.81};  // fator de desconto em cada data

// MtM do netting set A em cada cenário (linha) e data (coluna). Em t = 0 é o mesmo em todos.
const double VA[S][N] = {{0, 300, 500}, {0, 100, -100}, {0, -100, 100}, {0, -300, -500}};
// MtM de A na data de margem t - MPOR (a última chamada honrada antes de t)
const double VA_lag[S][N] = {{0, 260, 450}, {0, 120, -40}, {0, -60, 130}, {0, -320, -480}};
// MtM do netting set B (outra contraparte, sem CSA)
const double VB[S][N] = {{0, -200, -300}, {0, 50, 100}, {0, 0, -50}, {0, 150, 250}};

double pos(double x) { return std::max(x, 0.0); }
double neg(double x) { return std::max(-x, 0.0); }  // a parte negativa como número >= 0

void line() { std::printf("  %s\n", std::string(74, '-').c_str()); }

int g_fail = 0;
void same(const char* what, double hand, double lib) {
    const bool ok = std::fabs(hand - lib) < 1e-9 * std::max(1.0, std::fabs(hand));
    std::printf("  [%s] %-44s a mao %12.6f   biblioteca %12.6f\n", ok ? " OK  " : "FALHOU", what, hand, lib);
    if (!ok) ++g_fail;
}

}  // namespace

int main() {
    const CreditCurve cA = CreditCurve::flat("CPTY_A", 0.02, 0.40);
    const CreditCurve cB = CreditCurve::flat("CPTY_B", 0.03, 0.40);
    const CreditCurve own = CreditCurve::flat("NOS", 0.01, 0.40);
    const double s_b = 0.0100, s_l = 0.0020;  // spread de captação e de aplicação sobre o CDI

    std::printf("\nEXEMPLO A MAO: 4 cenarios, datas t = 0, 1, 2, vencimento T = 3. Valores em mil reais.\n");

    // ---- passo 1 ------------------------------------------------------------
    std::printf("\nPasso 1. Curvas de credito (hazard constante, R = 40%%, LGD = 60%%)\n");
    std::printf("  %-8s %10s %10s %10s %12s %12s %12s\n", "t", "Q_A(t)", "Q_B(t)", "Q_nos(t)", "PD_A[t,t+1)",
                "PD_B[t,t+1)", "PD_nos[t,t+1)");
    line();
    for (int i = 0; i < N; ++i)
        std::printf("  %-8.0f %10.6f %10.6f %10.6f %12.6f %12.6f %12.6f\n", ts[i], cA.survival(ts[i]),
                    cB.survival(ts[i]), own.survival(ts[i]), cA.default_prob(ts[i], ts[i] + 1),
                    cB.default_prob(ts[i], ts[i] + 1), own.default_prob(ts[i], ts[i] + 1));
    std::printf("  Q(t) = exp(-lambda t);  PD[t,t+1) = Q(t) - Q(t+1).  lambda: A 2%%, B 3%%, nos 1%%.\n");

    // ---- passo 2 ------------------------------------------------------------
    std::printf("\nPasso 2. Exposicao do netting set A, sem CSA\n");
    std::printf("  %-10s %8s %8s %8s %8s | %8s %8s\n", "", "cen 1", "cen 2", "cen 3", "cen 4", "EPE", "ENE");
    line();
    double epeA[N], eneA[N], epeA_d[N], eneA_d[N];
    for (int i = 0; i < N; ++i) {
        epeA[i] = eneA[i] = 0.0;
        for (int s = 0; s < S; ++s) epeA[i] += pos(VA[s][i]) / S, eneA[i] += neg(VA[s][i]) / S;
        epeA_d[i] = D[i] * epeA[i];
        eneA_d[i] = D[i] * eneA[i];
        std::printf("  V(%.0f)      %8.0f %8.0f %8.0f %8.0f | %8.1f %8.1f\n", ts[i], VA[0][i], VA[1][i], VA[2][i],
                    VA[3][i], epeA[i], eneA[i]);
    }
    std::printf("  EPE = media de max(V,0); ENE = media de max(-V,0). Descontadas (x D):\n");
    for (int i = 0; i < N; ++i)
        std::printf("    t=%.0f  D=%.2f  EPE* = %6.2f  ENE* = %6.2f\n", ts[i], D[i], epeA_d[i], eneA_d[i]);

    // ---- passo 3 ------------------------------------------------------------
    std::printf("\nPasso 3. CVA e DVA de A, sem CSA (ponto da esquerda: a EPE* de t vale para [t, t+1))\n");
    std::printf("  %-8s %8s %10s %10s %12s %12s\n", "[t,t+1)", "EPE*", "PD_A", "Q_nos(t)", "CVA unilat.",
                "CVA bilat.");
    line();
    double cva_u = 0.0, cva = 0.0, dva = 0.0;
    for (int i = 0; i < N; ++i) {
        const double t1 = i + 1 < N ? ts[i + 1] : T;
        const double u = cA.lgd() * epeA_d[i] * cA.default_prob(ts[i], t1);
        const double b = u * own.survival(ts[i]);
        cva_u += u;
        cva += b;
        dva += own.lgd() * eneA_d[i] * own.default_prob(ts[i], t1) * cA.survival(ts[i]);
        std::printf("  [%.0f,%.0f)    %8.2f %10.6f %10.6f %12.6f %12.6f\n", ts[i], t1, epeA_d[i],
                    cA.default_prob(ts[i], t1), own.survival(ts[i]), u, b);
    }
    std::printf("  %-50s %12.6f %12.6f\n", "soma", cva_u, cva);
    std::printf("  CVA = LGD x EPE* x PD (x Q_nos no bilateral). DVA (espelho, com ENE*, PD_nos e Q_A) = %.6f\n",
                dva);

    // ---- passo 4 ------------------------------------------------------------
    std::printf("\nPasso 4. CSA em A: threshold 100 dos dois lados, MTA 50, colateral pela regra em V(t - MPOR)\n");
    Csa csa;
    csa.threshold_cpty = csa.threshold_own = 100.0;
    csa.mta_cpty = csa.mta_own = 50.0;
    double C[S][N], E[S][N];
    std::printf("  %-6s %-4s %8s %10s %8s %10s %16s %8s %8s\n", "cen", "t", "V_lag", "exigido", "antes", "delta",
                "decisao", "C", "E=V-C");
    line();
    for (int s = 0; s < S; ++s) {
        double held = csa.required(VA[s][0]);  // hoje: o exigido em V(0) = 0
        for (int i = 0; i < N; ++i) {
            if (i > 0) {
                const double before = held, req = csa.required(VA_lag[s][i]), delta = req - before;
                held = csa.call(held, VA_lag[s][i]);
                const char* why = held == before ? (delta == 0.0 ? "nada a chamar" : "|delta| < MTA") : "transfere";
                std::printf("  %-6d %-4.0f %8.0f %10.0f %8.0f %10.0f %16s %8.0f %8.0f\n", s + 1, ts[i],
                            VA_lag[s][i], req, before, delta, why, held, VA[s][i] - held);
            }
            C[s][i] = held;
            E[s][i] = VA[s][i] - held;
        }
    }
    double epeC_d[N], eneC_d[N], cvaC = 0.0, dvaC = 0.0;
    for (int i = 0; i < N; ++i) {
        double p = 0.0, q = 0.0;
        for (int s = 0; s < S; ++s) p += pos(E[s][i]) / S, q += neg(E[s][i]) / S;
        epeC_d[i] = D[i] * p;
        eneC_d[i] = D[i] * q;
        const double t1 = i + 1 < N ? ts[i + 1] : T;
        cvaC += cA.lgd() * epeC_d[i] * cA.default_prob(ts[i], t1) * own.survival(ts[i]);
        dvaC += own.lgd() * eneC_d[i] * own.default_prob(ts[i], t1) * cA.survival(ts[i]);
        std::printf("  t=%.0f: EPE colateralizada %6.2f (sem CSA %6.2f), EPE* %6.2f\n", ts[i], p, epeA[i], epeC_d[i]);
    }
    std::printf("  exigido(V) = max(V - 100, 0) - max(-V - 100, 0).  CVA com CSA = %.6f (sem CSA %.6f)\n", cvaC,
                cva);

    // ---- passo 5 ------------------------------------------------------------
    std::printf("\nPasso 5. FVA de A com o CSA (colateral reutilizavel: F = V - C = E), s_b = 100bp, s_l = 20bp\n");
    std::printf("  %-8s %10s %10s %12s %10s %10s\n", "[t,t+1)", "E[DF+]", "E[DF-]", "Q_A Q_nos", "FCA", "FBA");
    line();
    double fca = 0.0, fba = 0.0, fpA_d[N], fnA_d[N];
    for (int i = 0; i < N; ++i) {
        double p = 0.0, q = 0.0;
        for (int s = 0; s < S; ++s) p += pos(E[s][i]) / S, q += neg(E[s][i]) / S;  // com reuso, F = E
        fpA_d[i] = D[i] * p;
        fnA_d[i] = D[i] * q;
        const double t1 = i + 1 < N ? ts[i + 1] : T;
        const double w = cA.survival(ts[i]) * own.survival(ts[i]);
        const double a = s_b * fpA_d[i] * w * (t1 - ts[i]), b = s_l * fnA_d[i] * w * (t1 - ts[i]);
        fca += a;
        fba += b;
        std::printf("  [%.0f,%.0f)    %10.2f %10.2f %12.6f %10.6f %10.6f\n", ts[i], t1, fpA_d[i], fnA_d[i], w, a, b);
    }
    std::printf("  %-44s %10.6f %10.6f   FVA = FCA - FBA = %.6f\n", "soma", fca, fba, fca - fba);

    // ---- passo 6 ------------------------------------------------------------
    std::printf("\nPasso 6. Portfolio = A (sem CSA, para isolar o efeito) + B (outra contraparte, sem CSA)\n");
    std::printf("  %-6s %-4s %8s %8s %10s %10s %12s %12s\n", "cen", "t", "F_A=V_A", "F_B=V_B", "F_port",
                "max(F_port)", "aloc. A", "aloc. B");
    line();
    double fpP_d[N] = {0}, fnP_d[N] = {0}, fpB_d[N] = {0}, fnB_d[N] = {0}, epeB_d[N] = {0}, eneB_d[N] = {0},
           allocA[N] = {0}, allocB[N] = {0};
    for (int i = 0; i < N; ++i)
        for (int s = 0; s < S; ++s) {
            const double fp = VA[s][i] + VB[s][i];
            const bool on = fp > 0.0;  // Euler: cada um "paga" a sua parte de F_port quando F_port > 0
            fpP_d[i] += D[i] * pos(fp) / S;
            fnP_d[i] += D[i] * neg(fp) / S;
            fpB_d[i] += D[i] * pos(VB[s][i]) / S;
            fnB_d[i] += D[i] * neg(VB[s][i]) / S;
            epeB_d[i] += D[i] * pos(VB[s][i]) / S;
            eneB_d[i] += D[i] * neg(VB[s][i]) / S;
            allocA[i] += on ? D[i] * VA[s][i] / S : 0.0;
            allocB[i] += on ? D[i] * VB[s][i] / S : 0.0;
            if (i > 0)
                std::printf("  %-6d %-4.0f %8.0f %8.0f %10.0f %10.0f %12.0f %12.0f\n", s + 1, ts[i], VA[s][i],
                            VB[s][i], fp, pos(fp), on ? VA[s][i] : 0.0, on ? VB[s][i] : 0.0);
        }
    double cvaB = 0.0, dvaB = 0.0, fcaA = 0.0, fcaB = 0.0, fcaP = 0.0, fbaA = 0.0, fbaB = 0.0, fbaP = 0.0,
           eulA = 0.0, eulB = 0.0;
    for (int i = 0; i < N; ++i) {
        const double t1 = i + 1 < N ? ts[i + 1] : T, dt = t1 - ts[i];
        cvaB += cB.lgd() * epeB_d[i] * cB.default_prob(ts[i], t1) * own.survival(ts[i]);
        dvaB += own.lgd() * eneB_d[i] * own.default_prob(ts[i], t1) * cB.survival(ts[i]);
        const double wA = cA.survival(ts[i]) * own.survival(ts[i]), wB = cB.survival(ts[i]) * own.survival(ts[i]);
        fcaA += s_b * epeA_d[i] * wA * dt;  // sem CSA, F_A = V_A
        fbaA += s_l * eneA_d[i] * wA * dt;
        fcaB += s_b * fpB_d[i] * wB * dt;
        fbaB += s_l * fnB_d[i] * wB * dt;
        fcaP += s_b * fpP_d[i] * own.survival(ts[i]) * dt;  // portfólio: só Q_nos (docs/conceitos/credito_csa_xva.md, seção 9.5)
        fbaP += s_l * fnP_d[i] * own.survival(ts[i]) * dt;
        eulA += s_b * allocA[i] * own.survival(ts[i]) * dt;
        eulB += s_b * allocB[i] * own.survival(ts[i]) * dt;
    }
    for (int i = 0; i < N; ++i)
        std::printf("  t=%.0f: E[D F_port+] %6.2f  vs  E[D F_A+] + E[D F_B+] = %6.2f + %6.2f = %6.2f\n", ts[i],
                    fpP_d[i], epeA_d[i], fpB_d[i], epeA_d[i] + fpB_d[i]);
    std::printf("\n  CVA:  A %.6f + B %.6f = portfolio %.6f   (soma: cada um tem o seu default)\n", cva, cvaB,
                cva + cvaB);
    std::printf("  FCA isolado: A %.6f + B %.6f = %.6f\n", fcaA, fcaB, fcaA + fcaB);
    std::printf("  FCA no liquido do portfolio (peso Q_nos): %.6f\n", fcaP);
    std::printf("  Alocacao de Euler do FCA do portfolio: A %.6f, B %.6f (soma %.6f)\n", eulA, eulB, eulA + eulB);

    // ---- passo 7 ------------------------------------------------------------
    std::printf("\nPasso 7. Conferencia: as mesmas medias passadas para a biblioteca\n");
    auto profile = [&](const char* id, const double* epe, const double* ene, const double* fp, const double* fn) {
        NettingSetProfile p;
        p.id = id;
        p.maturity = T;
        p.t.assign(ts, ts + N);
        p.epe_disc.assign(epe, epe + N);
        p.ene_disc.assign(ene, ene + N);
        p.fund_pos_disc.assign(fp, fp + N);
        p.fund_neg_disc.assign(fn, fn + N);
        return p;
    };
    const SpreadCurve borrow = SpreadCurve::flat("b", s_b), lend = SpreadCurve::flat("l", s_l);
    XvaInputs inA{cA, own, borrow, lend, true};
    const XvaResult rA = compute_xva(profile("A", epeA_d, eneA_d, epeA_d, eneA_d), inA);
    XvaInputs uni = inA;
    uni.survival_weighting = false;
    same("CVA de A, unilateral", cva_u, compute_xva(profile("A", epeA_d, eneA_d, epeA_d, eneA_d), uni).cva);
    same("CVA de A, bilateral", cva, rA.cva);
    same("DVA de A", dva, rA.dva);
    const XvaResult rC = compute_xva(profile("A", epeC_d, eneC_d, fpA_d, fnA_d), inA);
    same("CVA de A com CSA", cvaC, rC.cva);
    same("DVA de A com CSA", dvaC, rC.dva);
    same("FCA de A com CSA", fca, rC.fca);
    same("FBA de A com CSA", fba, rC.fba);

    // portfólio: os trades são só marcadores (o perfil foi montado à mão acima)
    NettingSet nsA("A", "Contraparte A", "CPTY_A"), nsB("B", "Contraparte B", "CPTY_B");
    nsA.add_trade({"a1", "", "", SwapDiPre{0.0, T, 0.10, 1.0, true}});
    nsB.add_trade({"b1", "", "", SwapDiPre{0.0, T, 0.10, 1.0, true}});
    Portfolio pf("exemplo");
    pf.add(nsA).add(nsB);
    PortfolioProfile pp;
    pp.maturity = T;
    pp.t.assign(ts, ts + N);
    pp.sets = {profile("A", epeA_d, eneA_d, epeA_d, eneA_d), profile("B", epeB_d, eneB_d, fpB_d, fnB_d)};
    pp.fund_pos_disc.assign(fpP_d, fpP_d + N);
    pp.fund_neg_disc.assign(fnP_d, fnP_d + N);
    PortfolioXvaInputs pin;
    pin.counterparties.emplace("CPTY_A", cA);
    pin.counterparties.emplace("CPTY_B", cB);
    pin.own = own;
    pin.borrow = borrow;
    pin.lend = lend;
    const PortfolioXvaResult rp = compute_portfolio_xva(pf, pp, pin);
    same("CVA do portfolio", cva + cvaB, rp.cva);
    same("DVA do portfolio", dva + dvaB, rp.dva);
    same("FCA isolado (soma)", fcaA + fcaB, rp.fca_standalone);
    same("FBA isolado (soma)", fbaA + fbaB, rp.fba_standalone);
    same("FCA do portfolio", fcaP, rp.fca);
    same("FBA do portfolio", fbaP, rp.fba);
    same("Euler: alocacao A + alocacao B = FCA portfolio", eulA + eulB, rp.fca);

    std::printf("\n%s\n", g_fail ? "FALHOU" : "TUDO BATE");
    return g_fail ? 1 : 0;
}
