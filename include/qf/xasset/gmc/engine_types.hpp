#pragma once
// TIPOS INTERNOS DO MOTOR: o trade depois de compilado (datas viram nós, nomes viram índices) e as tabelas que ele usa.
// Só dados. Quem os preenche é engine_compile*.hpp; quem os lê, os kernels de preço.

#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "aad/number.hpp"
#include "qf/xasset/gmc/results.hpp"

namespace qf::xa::gmc::detail {

struct EngineTypes {
    static constexpr double kKnownRate = 1e-18;  // cap e floor: com variância abaixo disto, a taxa já é conhecida
    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;
    enum Measure : std::size_t { kCva, kDva, kFva, kCol, kMeasures };
    using Vec = std::array<double, kMeasures>;  // um peso, adjunto ou valor por medida
    static void axpy4(Vec& a, const Vec& b, double x) {
        for (std::size_t m = 0; m < kMeasures; ++m) a[m] += b[m] * x;
    }
    // Por nó i e fixing j: variância de ln c até j (vc) e covariância com ln X (h); por nó, variância de ln X até o fim (vx).
    // `bridge`: a da ponte browniana dos fixings entre nós
    template <class T>
    struct RatioVar {
        std::vector<T> vc, h, vx, bridge;
    };
    // Por nó i e fixing j: e^{variância até j} - 1 de cada ativo, o mesmo da covariância, e as pontes brownianas
    template <class T>
    struct DailyVar {
        std::vector<T> gu, gv, guv, bu, bv;
    };
    struct TapeVol {  // só na fita com vega: vols e o que se calcula delas, antes da marca
        VolSet<aad::Number> vol;
        std::vector<std::vector<aad::Number>> mu, K;
        std::vector<RatioVar<aad::Number>> ratio;
        std::vector<DailyVar<aad::Number>> daily;
        std::vector<std::vector<aad::Number>> rate;  // variância de ln R, por nó
        std::vector<std::vector<aad::Number>> cov;   // RateCov::var
        std::vector<std::vector<aad::Number>> fwd;   // variância de ln F das europeias, por nó
    };
    // ---- trade compilado -------------------------------------------------------
    enum class FlowKind : std::uint8_t { Fixed, Scalar, Option, Log, Asian, Ratio, Daily, Credit, Cash };  // Credit: s_dom é o slot da hazard
    struct Flow {
        FlowKind kind = FlowKind::Fixed;
        bool fx = false;       // forward pela razão de títulos (senão, e^{mu (T-t)})
        std::uint32_t pay = 0, fix = 0;                 // índices de nó
        std::uint32_t s_pay = kNone, s_for = kNone, s_dom = kNone;  // slots de desconto
        std::uint32_t x = kNone;
        double a = 0.0, strike = 0.0, mu = 0.0, w = 1.0;  // w = +1 call, -1 put
        std::uint32_t log = kNone;  // índice em logs_
        std::uint32_t asian = kNone;  // índice em asians_
        bool option = false;          // só em Asian
        std::uint32_t phi = kNone;    // salto do câmbio: fator por nó, em phi_
        double known = 1.0;           // só em Asian e Daily: escala do que já fixou até hoje
        std::uint32_t ratio = kNone;  // índice em ratios_ (Daily: em dailies_)
        RatioFx rfx = RatioFx::Fixed;
        double vs = 1.0;              // smile: multiplica a variância que apreça a opção
        std::uint32_t fwd = kNone;    // só em Option: índice em forwards_
        std::uint32_t cov = kNone;    // só em Asian, Ratio e Daily com opção: índice em covs_
        std::uint32_t bar = kNone;    // só em Option: índice em barriers_
        double level = 0.0;           // a barreira
        std::uint32_t look = kNone;   // só em Option: índice em lookbacks_
        std::uint32_t phi0 = kNone;   // só em lookback: como phi, sem default nenhum. O extremo foi visto antes do salto
        std::uint32_t lag = kNone, lag_y = kNone;  // Scalar, Option, Asian e Daily: atraso do fixing de cada ativo, índices em covs_
    };
    // O que os JUROS somam às variâncias de uma opção sobre vários fixings, por canal, nó i e fixing j. A parte só dos ativos
    // continua onde estava. Com a^(x,d)(m) = o quanto cada fator mexe, no passo m, em ln do forward de x para o dia d
    // (+ carga da curva do numerário, - carga da estrangeira, + sigma), cada canal é uma soma de  sum_m tau b1' R b2:
    //   Asian   0: a_j . A_j      1: a_j . a_L     2: a_L . a_L          (1 e 2 só com strike flutuante; L: o dia do strike)
    //   Ratio   0: c_j . C_j      1: c_j . y_L     2: y_L . y_L          (c = x - y; L: o último fixing)
    //   Daily   0: x_j . X_j      1: y_j . Y_j     2: ( x_j . Y_j + y_j . X_j ) / 2
    //   Scalar  0: a_j . ( n_T - n_j )     o atraso do fixing: n = carga da curva do numerário, T = `last` = o pagamento.
    //                                      O termo do dia j, visto de t, vira  F_j e^{-c}
    // Maiúscula: a média de a_k com pesos w_j em k = j e 2 w_k em k > j. É o que a soma dupla dos segundos momentos pede. Com os
    // pesos do contrato no lugar dos pesos vezes o forward, a tabela não depende do caminho, e o custo por caminho segue linear.
    struct RateCov {
        FlowKind kind = FlowKind::Asian;
        std::vector<std::uint32_t> assets;
        std::vector<int> day;
        std::vector<double> w;
        int last = 0;
        std::uint32_t end = 0;        // nós antes do último dia
        std::vector<double> var;      // [canal][nó][fixing]
        std::vector<double> boost;    // Asian: e^{var}, e Scalar: e^{-var}, para não refazer a exponencial em cada caminho (sem smile)
        std::size_t begin = 0;        // posição em Acc::conv
        std::size_t channels() const { return kind == FlowKind::Scalar || (kind == FlowKind::Asian && last == 0) ? 1 : 3; }
        std::size_t at(std::size_t ch, std::size_t i, std::size_t j) const { return (ch * end + i) * day.size() + j; }
    };
    struct BarrierState {             // a probabilidade de não ter tocado, por nó, é Work::alive
        std::uint32_t x = 0, end = 0;
        double lnH = 0.0;
        bool up = false, in = false, daily = false;
        bool american = false;        // a barreira é a fronteira de exercício, uma por nó: Work::edge. Vivo = ainda não exercida
        double K = 0.0;
        std::uint32_t flow = kNone;
        double side() const { return up ? 1.0 : -1.0; }
    };
    struct LookbackState {            // ln do extremo até cada nó é Work::peak
        std::uint32_t x = 0, end = 0;
        bool max = false, floating = false, daily = false;
        double extreme = 0.0;
        double side() const { return max ? 1.0 : -1.0; }
    };
    struct ForwardVar {               // variância de ln F(t, fixing) = ln S + ln P_for - ln P_dom que ainda falta, por nó
        std::uint32_t x = 0, end = 0;
        std::vector<double> var;
        std::size_t begin = 0;        // posição em Acc::conv
    };
    struct RatioFlow {
        struct Span {
            std::uint32_t left = 0, right = 0;           // nós de início e fim do trecho
            std::uint32_t l_log = kNone, r_log = kNone;  // E_t[ e^{D_T} c(nó) X ], em logs_
        };
        struct Fix {
            int day = 0;
            double w = 0.0, u = 0.0;
            std::uint32_t span = 0, a = 0, b = 0;
        };
        std::uint32_t x = 0, y = 0;  // S e S_per
        std::uint32_t base = kNone;  // E_t[ e^{D_T} X ], em logs_ (Fixed: o título)
        double known = 0.0, vs = 1.0;
        std::uint32_t cov = kNone;   // índice em covs_
        std::vector<Span> spans;
        std::vector<Fix> fix;
    };
    // Média: cada fixing fica entre dois nós (u: fração do caminho) e dentro de um mês (span)
    struct AsianFlow {
        struct Span {
            std::uint32_t left = 0, right = 0;  // nós de início e fim do mês
            std::uint32_t l_dom = kNone, l_for = kNone, r_dom = kNone, r_for = kNone;
        };
        struct Fix {
            int day = 0;
            double w = 0.0, u = 0.0, var = 0.0;  // var = (b-a) u (1-u), em anos
            std::uint32_t span = 0, a = 0, b = 0;
        };
        double known = 0.0;  // soma do que fixou até hoje
        bool floating = false;
        Fix last;            // strike flutuante: S(t_fix), com peso 1
        std::vector<Span> spans;
        std::vector<Fix> fix;
        std::vector<double> growth;  // [dias à frente] (vol constante) ou [dia] (por prazo): e^{variância} - 1
    };
    // Soma de peso (c - K) X, dia a dia:  u = peso C,  v = K peso X,  com as mesmas datas nos dois
    struct DailyFlow {
        std::uint32_t x = 0, y = 0;  // C e X
        double known = 0.0;          // o que já fixou, em R$, com sinal
        double vs = 1.0;
        std::uint32_t cov = kNone;   // índice em covs_
        AsianFlow u, v;
    };
    // Fluxo lognormal: a * exp( sum_j c_j L_j ) pago em T, em que cada L_j é o log de uma
    // quantidade descontada cuja esperança é um título:
    //     D_x = -int_t^x r_num           E_t e^{D_x} = P_num(t,x)
    //     Q_x = D_x + ln S(x)            E_t e^{Q_x} = S(t) P_for(t,x)
    //  Como tudo é gaussiano,  E_t[ e^{sum c_j L_j} ] = prod_j (E_t e^{L_j})^{c_j} * e^{K(t)},
    //     K(t) = 1/2 ( Var_t[sum c_j L_j] - sum c_j Var_t[L_j] )     determinístico, por nó.
    //  CDI com leverage p em [S,T]:   (1-p) D_T + p D_S
    //  Reset S(u)/S(s) pago em T:     D_T + (Q_u - D_u) - (Q_s - D_s)
    //  O gradiente continua sendo valor * c_j em cada título: o adjoint não precisa de fita.
    struct LogTerm {
        double c = 0.0;
        std::uint32_t node = 0;
        bool index = false;            // Q (true) ou D (false)
        std::uint32_t slot = kNone;
        std::uint32_t x = kNone;       // ativo de Q
    };
    struct LogFlow {
        std::vector<LogTerm> terms;
        std::vector<double> K;         // por nó
        std::size_t begin = 0, nodes = 0;  // posição em Acc::conv; nós antes do pagamento
    };
    struct CdiLeg {
        std::uint32_t begin = 0, end = 0;
        std::vector<std::uint32_t> reset;  // por nó: último pagamento <= nó (0 = hoje)
        std::vector<double> n;             // por nó: saldo * g do período (* accrued, se reset = hoje)
    };
    // Um período de GenericFloatLeg:  V(t) = X(t) P_f(t,E) ( a e^g + b ),  g = ln R esperado em t
    struct FloatFlow {
        std::uint32_t pay = 0, start = 0;   // nós
        std::uint32_t fix = kNone;          // Term: nó do fixing. kNone: 1D
        std::uint32_t x = kNone, p = 0, proj = kNone;  // câmbio, curva de projeção, posição em proj_ (1D)
        std::uint32_t s_pay = kNone, s_end = kNone, s_start = kNone;  // P_f(E), P_p(E), P_p(S)
        double a = 0.0, b = 0.0;            // a = 0: taxa já conhecida
        std::uint32_t phi = kNone;
        std::uint32_t opt = kNone;          // cap e floor: índice em caplets_.  V = X P_f(t,E) a w ( e^g N(w d1) - strike N(w d2) )
        double strike = 0.0, w = 1.0;
    };
    struct Caplet {
        std::uint32_t c = 0, end = 0, start = 0, pay = 0;  // curva-base; nó em que R fica conhecido; nós do período
        std::vector<double> var;                           // por nó: variância de ln R que ainda falta
        std::size_t begin = 0;                             // posição em Acc::conv
        bool continuous = false;                           // conta também o que a taxa anda dentro do mês
    };
    struct TradeC {
        std::uint32_t ns = 0, group = kNone, maturity = 0;
        std::uint32_t f0 = 0, f1 = 0, l0 = 0, l1 = 0, r0 = 0, r1 = 0;
        std::uint32_t alive = kNone;  // extinguisher: 1 / sobrevivência até cada nó, em alive_
        double share = 1.0;           // Role::share
    };
    struct Slot {  // um fator de desconto distinto (curva, vencimento), calculado 1x por data
        std::uint32_t curve = 0, node = 0, bucket = 0;
        double theta = 0.0;
    };
    struct Group {
        Csa csa;
        std::string name;  // netting set / CSA
        std::uint32_t ns = 0;
        std::vector<std::uint32_t> trades;
        std::optional<double> balance;
        std::vector<std::uint32_t> lag;      // por data de exposição: nó t - MPOR (kNone se t < MPOR); na devolução, o da última chamada
        std::vector<char> can_call;          // por data de exposição: há chamada de margem?
        std::vector<char> release;           // fora do calendário, mas um trade venceu: o colateral dele volta
        std::vector<std::vector<std::uint32_t>> used_by;  // por nó: datas de exposição que o usam como defasado
    };
    // ---- extinguisher: um netting set por "mundo" -------------------------------------------
    // Dado o mercado, só o estado das referências falta saber, e ele é independente do mercado. Cada combinação de
    // estados vira um netting set, e a média entre elas entra nos pesos das medidas: exata, sem sortear defaults.
    //   Alive  a referência vive                       CVA: q (1 - k)   DVA, FVA e ColVA: q
    //   Joint  quebra no mesmo instante que o cliente  CVA: q k         0        (o colateral ainda é o de antes)
    //   Gone   já tinha quebrado                       CVA: 1 - q       1 - q
    // q: a referência chega viva à data, dado que o cliente chegou. k: parte dos defaults do cliente que a derruba.
    // V do trade vivo: cada fluxo vezes S(T)/S(t), S = exp(-(1 - recovery) x hazard acumulada da referência).
    struct World {
        std::size_t book = 0;
        std::vector<double> cva, other;       // [data], preenchidos por compile_weights
        std::vector<char> state;              // por referência do netting set: 0 vive, 1 junto, 2 já quebrou
        // Referência de CDS: a chance de estar viva muda de cenário para cenário, S = exp(-hazard acumulada nele). O peso é
        // S e^{C} nos mundos em que ela chega viva e 1 - S e^{C} no outro; C: choque comum acumulado, que não houve se o cliente vive
        struct Path {
            std::uint32_t proj = 0, curve = 0;  // conta em proj_ e curva
            bool gone = false;
            std::vector<double> common;         // [data]: C
        };
        std::vector<Path> paths;
    };
    struct Role {               // de um trade num mundo
        double share = 1.0;     // parte do valor que entra na exposição
        bool margin = true;     // entra no colateral
        bool before = false;    // vale pelo câmbio de antes do salto
    };
    struct Reference {
        Extinguisher x;
        bool joint_world = false;
        std::string curve = {};  // referência de CDS: a hazard dela é simulada
    };
    // Quanto o choque de cada fator da curva, num instante, mexe em int_t^x f:  S[gap-1]/12 + theta vol[gap] + first vol[1]
    struct Load {
        int gap = 0;
        double theta = 0.0, first = 0.0;
    };
    struct RatePoint {  // a variância do nó i soma  w a' R a  dos pontos com m >= i,  a = carga(end) - carga(start)
        std::size_t m = 0;
        double w = 0.0;
        std::array<Load, 2> side{};
    };
    // K(t) de um fluxo lognormal, exato para o esquema simulado. No passo m -> m+1 o choque de
    // D_x é -sum_{b > b_m} s_num[b - b_m] dt_b, e o de Q_x é o mesmo com a curva estrangeira mais
    // sigma_S dW_S (as parcelas da curva doméstica se cancelam).
    struct ConvexityFactors {  // [num#k ..., e por ativo: for#k ..., ativo], e a correlação deles
        struct Asset {
            std::size_t x = 0, fgn = 0, off = 0, spot = 0;
        };
        std::size_t num = 0, F = 0;
        std::vector<Asset> assets;
        std::vector<double> R;
        const Asset* of(const LogTerm& t) const {
            if (!t.index) return nullptr;
            for (const auto& a : assets)
                if (a.x == t.x) return &a;
            throw std::logic_error("LogFlow: ativo sem fatores");
        }
    };
    // Fatores de um RateCov num passo: quanto cada um mexe em ln do forward do ativo s para o dia d. O sigma fica à parte, em sig
    struct CovSetup {
        ConvexityFactors cf;
        std::vector<const ConvexityFactors::Asset*> as;
        std::size_t K = 0;                              // fatores da curva do numerário
        std::vector<std::vector<std::array<std::uint8_t, 2>>> form;  // (perfil 1, perfil 2) por canal
    };
    static constexpr std::uint8_t kLagProfile = 9;
    // Preço de um fluxo Ratio e, se `g` não for nulo, as derivadas dele. Tudo em valores descontados:
    //   B = E[e^{D_T} X],  p_j = peso E[e^{D_T} c_j X],  R = o que já fixou
    //   Fixed, Outside   Black( sum p, (K - R) B )              var = ln(1 + Q / M^2)
    //   Inside           Black( R B + sum p, K P )              segundo momento com h_j = cov(ln c_j, ln X)
    struct RatioGrad {
        double dR = 0.0, dB = 0.0, dP = 0.0, dvx = 0.0;
        std::vector<double> p, dp, dvc, dh;  // dp: em ln p_j
    };
    // Forward do mês `s` da média, visto do nó i: ln F(dia) = lnL + slope * (dia - day0)
    template <class T>
    struct SpanLine {
        T lnL, slope;
        int day0;
    };
    // Derivadas de um fluxo Daily: no que já fixou (dD), em ln de cada fixing futuro (eu, ev) e nas tabelas de DailyVar
    struct DailyGrad {
        double dD = 0.0;
        std::vector<double> eu, ev, du, dv, duv;
    };
    static constexpr double kNoVar = 1e-10;  // S(t_fix) e a média são a mesma coisa: sem opcionalidade
    // Saldo do grupo g no caminho com MTA (1 + s): chama se |d| / MTA > level. Devolve os XVAs do
    // caminho (a menos de uma constante; só o que depende do saldo) e a chamada feita com o menor |d| / MTA: subindo o
    // MTA, é a primeira a deixar de ocorrer.
    struct Replay {
        Vec xva{};
        double level = 1e300;                    // |d| / MTA dessa chamada
        double sign_over_mta = 0.0;
        std::size_t e = 0, source = kNone;       // data dela, e a da última chamada antes (kNone: saldo inicial)
    };
    struct PriceVar {
        double flat = 0.0;
        std::vector<double> sum;  // acumulada por dia; vazio: vol constante
    };
};

}  // namespace qf::xa::gmc::detail
