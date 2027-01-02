#pragma once
// =============================================================================
//  Monte Carlo genérico dirigido por metadados + XVA + 3 modos de sensibilidade
//  (protótipo da arquitetura de docs/arquitetura/arquitetura_xva_aad_producao.md)
// =============================================================================
//
//  ONDE ESTÁ CADA COISA (tudo em qf/xasset/gmc/)
//    market, trades, config      o que se entrega ao motor
//    builders                    trades comuns numa linha
//    results, spreads            o que sai, e CR01, FTP01 e bump sem resimular
//    engine                      a classe: interface pública e o índice das partes de dentro
//    engine_*                    os corpos, um arquivo por assunto
//
//  ENTRADA (metadados, por nome)         COMPILAÇÃO (1x)            CAMINHO (N x)
//  CurveRiskFactors, ScalarRiskFactors -> fatores ativos, Cholesky -> simula, precifica,
//  CorrelationData, GenericNettingSet     da submatriz, drifts,       colateral, acumula
//                                         trades com datas inteiras   (nada fica na RAM)
//
//  RELÓGIO. O tempo é contado em DIAS ÚTEIS inteiros (252/ano). Cada forward vale
//  num balde de h = 21 dias (1/12 de ano). A grade de simulação é um subconjunto dos
//  dias: os meses (Monthly, mais as datas t - MPOR dos CSAs) ou todos (Daily).
//
//  CURVA. f_c[j](t) = forward do balde j, indexada por VENCIMENTO (o mesmo modelo da
//  forma de Musiela, ver hjm_mf.hpp). No passo t -> t + dt, com i0 o balde de t:
//     f[j] += mu[d] dt + sqrt(dt) sum_k s[k][d] W_k,    d = j - i0 >= 1
//     mu_d  = (h/2) ( |S_d|^2 - |S_{d-1}|^2 ),   S_d = sum_{l=1}^{d} s[.][l]
//  (norma na correlação entre os fatores da curva). O martingal é exato nos vencimentos
//  mensais para QUALQUER dt <= 1 mês: h sum mu dt = Var/2 dos dois lados. Em vencimentos
//  no meio do balde (grade diária) sobra um resíduo ~ s^2 h^2/8 por ano (< 1e-6).
//  Curva estrangeira de um câmbio leva ainda o ajuste quanto: - sigma_X sum_k s[k][d] rho(k,X).
//
//  POR QUE O ADJOINT HÍBRIDO DISPENSA A FITA. drift e ruído não dependem de f0 nem de
//  S0, então df[j](t)/df0[j] = 1. Com G_c(m) = int_0^{t_m} f0_c:
//     d ln P_c(t_i,T_m) = dG_c(i) - dG_c(m)      d ln B(t_i) = dG_num(i)
//     d ln S(t_i) = d ln S0 + dG_dom(i) - dG_for(i)
//  TODO adjunto cai num vetor por (curva, data), acumulado entre os caminhos; f0 sai no
//  fim, uma vez, por dG(m)/df0[b] = dias do balde b antes de t_m. O gradiente de um fluxo
//  é o próprio valor do fluxo, então o adjunto de um trade custa como precificá-lo.
//
//  Com CSA, o peso de V(t) só é conhecido depois (o colateral de t + MPOR o usa, e o MTA
//  arrasta o saldo). Por isso são duas passadas por caminho: (1) valores e pesos, com
//  uma varredura reversa ESCALAR por grupo de colateral; (2) o mesmo caminho de novo
//  (mesmos Z), espalhando os pesos. A memória não depende do número de caminhos.
//
//  VEGA (GenericConfig::vega). A vol entra em cada passo, então os vetores G_c não bastam: o
//  choque do passo m só afeta os usos de f DEPOIS dele. A passada 2 anda de trás para a frente,
//  desfazendo os incrementos, com um adjunto bar_f[j] por balde. No passo m, com d = j - i0:
//     bar_s[k][d] += bar_f[j] W_k       bar_mu[d] += bar_f[j] dt      bar_sigma += bar_lnS (W - sigma dt)
//  bar_mu e o adjunto da convexidade K dos fluxos lognormais são lineares nos caminhos: ficam no
//  acumulador e são revertidos UMA vez, no fim (soma acumulada S_d, correlação e quanto).
//  Com o drift Provided, mu é dado e não entra na vega.
//
//  MEDIDAS. Com C_g o colateral do grupo g, E = V - sum C_g e D = 1/B (ponto da esquerda):
//     CVA   = LGD_C sum E[D max( E,0)] PD_C w_C        w_C = Q_B   (first-to-default)
//     DVA   = LGD_B sum E[D max(-E,0)] PD_B w_B        w_B = Q_C
//     FVA   = sum (E[D max(F,0)] s_b - E[D max(-F,0)] s_l) w_F dt  = FCA - FBA
//             F = V (FundingCollateral::None)  ou  V - sum C_fund (FromCsa), com
//             C_fund = C_g com reuso, min(C_g,0) sem reuso
//             w_F = Q_C Q_B por netting set;  Q_B no líquido do portfólio
//     ColVA = sum (E[D max(C,0)] s_rec - E[D max(-C,0)] s_post) Q_C Q_B dt
//     total = CVA - DVA + FCA - FBA + ColVA + MVA     (a DEDUZIR de V(0))
//  Sinal do ColVA: + é custo. Pagamos s_rec sobre o que recebemos; ganhamos s_post sobre o que
//  entregamos (spreads sobre a taxa do numerário). survival_weighting = false: w = 1 em todos.
//  Padrões: crédito próprio com hazard 0 (Q_B = 1, DVA = 0), F = V e ColVA = 0.
//  MVA: custo da margem inicial, com o perfil IM(t) informado por fora (gmc/initial_margin.hpp). Sem perfil, zero. O KVA está em gmc/capital.hpp, fora do total.
//
//  Opção: a variância é a do FORWARD (ativo + juros dos dois lados). Na europeia é exata no esquema; sobre a média, em US$ e
//  no quanto, entra pela tabela RateCov. Forward de ativo com drift
//  determinístico: S e^{mu (T-t)} (ignora a covariância com os juros).

#include "qf/xasset/gmc/market.hpp"
#include "qf/xasset/gmc/trades.hpp"
#include "qf/xasset/gmc/config.hpp"
#include "qf/xasset/gmc/results.hpp"
#include "qf/xasset/gmc/capital.hpp"
#include "qf/xasset/gmc/engine_types.hpp"
#include "qf/xasset/gmc/engine.hpp"
#include "qf/xasset/gmc/engine_work.hpp"
#include "qf/xasset/gmc/engine_tape.hpp"
#include "qf/xasset/gmc/engine_run.hpp"
#include "qf/xasset/gmc/engine_worlds.hpp"
#include "qf/xasset/gmc/engine_compile.hpp"
#include "qf/xasset/gmc/engine_compile_trades.hpp"
#include "qf/xasset/gmc/engine_vol.hpp"
#include "qf/xasset/gmc/engine_fixings.hpp"
#include "qf/xasset/gmc/engine_simulation.hpp"
#include "qf/xasset/gmc/engine_price.hpp"
#include "qf/xasset/gmc/engine_asian.hpp"
#include "qf/xasset/gmc/engine_commodity.hpp"
#include "qf/xasset/gmc/engine_path_options.hpp"
#include "qf/xasset/gmc/engine_exposure.hpp"
#include "qf/xasset/gmc/engine_adjoint.hpp"
#include "qf/xasset/gmc/spreads.hpp"
#include "qf/xasset/gmc/builders.hpp"
