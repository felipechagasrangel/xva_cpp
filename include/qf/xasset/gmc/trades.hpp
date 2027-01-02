#pragma once
// TRADES: fluxos, pernas flutuantes, cláusulas (barreira, extinguisher, salto do câmbio, CDS) e o netting set.
// Para montar um trade comum numa linha, ver builders.hpp.

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "qf/xasset/gmc/market.hpp"

namespace qf::xa::gmc {

// ---- trades: fluxos genéricos -------------------------------------------------
//  Fluxo pago em t_pay, descontado em `curve`:
//    sem ativo   amount
//    com ativo   amount * S(t_fix)                          (option = false)
//                amount * max( +-(S(t_fix) - strike), 0 )   (option = true)
//  Se t_fix <= 0, o fixing já aconteceu e `fixing` é obrigatório.
//
//  RESET (IPCA Reset, year-on-year): com t_reset, o fluxo é  amount * S(t_fix) / S(t_reset),
//  com t_reset <= t_fix <= t_pay. Se t_reset <= 0, informe `reset_fixing`. A esperança leva a
//  convexidade exata do modelo (ver LogFlow). Exige S com RateDifferential contra o numerário.
//  Nos fluxos SEM reset, t_fix < t_pay usa o forward puro, sem a convexidade do atraso; para
//  incluí-la, passe reset_fixing = 1.
//
//  ASIÁTICO (média aritmética): com `average`, S(t_fix) vira A = sum_j peso_j S(t_j), t_j <= t_pay. As datas da
//  média NÃO viram nós da grade. No modelo a taxa curta é constante dentro do mês, e isso dá, entre dois nós:
//    fixing futuro   ln do forward é linear em t: interpolação exata entre os forwards dos dois nós
//    fixing passado  E[S(t_j) | S nos nós vizinhos] = S_a^{1-u} S_b^u e^{sigma^2 (b-a) u (1-u) / 2} (ponte browniana)
//  O NDF fica exato. A opção trata a média que falta como lognormal com os dois primeiros momentos exatos (Levy),
//  e o que já fixou abate o strike. Ver docs/conceitos/asiaticas.md.
//  STRIKE FLUTUANTE (`floating_strike`, só opção): amount * max( +-(S(t_fix) - A), 0 ), com a média terminando até
//  t_fix. Opção de troca (Margrabe) entre dois lognormais com médias, variâncias e covariância exatas.
struct AverageFixing {
    double t = 0.0;               // dia da média (<= 0: já aconteceu, e `value` é obrigatório)
    double weight = 0.0;          // > 0
    std::optional<double> value;  // a PTAX daquele dia
    std::optional<double> per_value;  // só em RatioFx::Daily: `value` é o preço em US$, e este é a PTAX do mesmo dia
};
//  RAZÃO DE DOIS ATIVOS (`per`): o preço em dólar de uma commodity simulada em reais, c = S_scalar / S_per. Com
//  A = c(t_fix), ou a média de c, e X = S_per no último fixing:
//    Fixed    amount * f(A)       quanto: o câmbio do contrato já está em `amount`
//    Outside  amount * X * f(A)   strike em US$, convertido pela PTAX final
//    Inside   amount * f(A * X)   strike em R$, com a média convertida pela PTAX final
//    Daily    amount * max( +-sum_j peso_j (c_j - strike) X_j, 0 )   strike em US$, cada dia convertido pela sua PTAX
//             (só opção sobre a média). Opção de troca entre sum peso S_scalar e strike * sum peso S_per: Margrabe, com o
//             que já fixou somado ao lado positivo (Kirk). Sem a convexidade do atraso até t_pay, como o asiático
//  f(y) = y ou max( +-(y - strike), 0 ). Nenhum fator novo: E[e^{D_T} c] sai exato da álgebra de LogFlow, com o ajuste
//  quanto na convexidade. Opção europeia: Black. Sobre a média: Levy, com a covariância exata entre os fixings e X.
//  `per` precisa ser o ativo com que `scalar` salta (jumps_with): no default os dois saltam juntos, e c não se mexe.
enum class RatioFx { Fixed, Outside, Inside, Daily };
// Barreira observada de hoje até o fixing. `up`: está acima do câmbio. `in`: a opção só vale se tocar (knock-in); senão, só se
// não tocar (knock-out). `daily`: só o fixing de cada dia conta; senão, qualquer instante. `touched`: já tocou
struct Barrier {
    double level = 0.0;
    bool up = false, in = false, daily = false, touched = false;
};

// Lookback sobre o extremo de hoje até o fixing. Strike fixo: a call paga (máximo - K)+ e a put, (K - mínimo)+. Com
// GenericFlow::floating_strike, a call paga câmbio final - mínimo e a put, máximo - câmbio final.
// `daily`: só o fixing de cada dia conta. `extreme`: o que já foi observado; 0 se o período começa hoje
struct Lookback {
    bool daily = false;
    double extreme = 0.0;
};

struct GenericFlow {
    std::string curve;
    double t_pay = 0.0;
    double amount = 0.0;
    std::string scalar;
    std::optional<double> t_fix;  // sem valor: t_pay
    std::optional<double> fixing;
    bool option = false;
    double strike = 0.0;
    bool call = true;
    std::optional<double> t_reset;
    std::optional<double> reset_fixing;
    std::vector<AverageFixing> average;  // em ordem de data; vazio: sem média
    bool floating_strike = false;        // com `average` e `option`: o strike é a média, e `strike` fica 0
    std::string per;                     // com ele, `fixing` e `value` são o preço da razão (US$)
    RatioFx ratio_fx = RatioFx::Fixed;
    std::optional<double> per_fixing;    // X, se o último fixing já passou e o pagamento não
    std::optional<Barrier> barrier;      // só na opção europeia sobre um ativo
    std::optional<Lookback> lookback;    // idem
    bool american = false;               // idem: exercício em qualquer dia até o fixing. Depois de exercida, tire o trade da carteira
    std::string credit;                  // curva de hazard: só paga se a referência estiver viva em t_alive. Fluxo fixo; com `scalar`, em moeda estrangeira
    double t_alive = 0.0;
    bool cash = false;                   // já devido: vale amount (x câmbio) em qualquer data até t_pay
    double vol_scale = 1.0;              // opção: vol do strike / vol no dinheiro. O motor preenche, se o mercado tem smile
};

// Que ponto do smile esta opção usa: ativo, strike e prazo. Sem valor: não é opção, já fixou ou não depende do strike
struct SmilePoint {
    std::string key;
    double strike = 0.0, years = 0.0;
};
inline std::optional<SmilePoint> smile_point(const GenericMarket& m, const GenericFlow& f) {
    if (!f.option || f.floating_strike || f.scalar.empty()) return std::nullopt;
    const bool inside = !f.per.empty() && f.ratio_fx == RatioFx::Inside;
    const std::string& usd = m.scalars[m.scalar(f.scalar)].drift.foreign;
    SmilePoint p{f.per.empty() || inside ? f.scalar : usd, f.strike, f.average.empty() ? f.t_fix.value_or(f.t_pay) : f.average.back().t};
    if (p.years <= 0.0) return std::nullopt;
    double known = 0.0, left = 0.0;
    for (const auto& q : f.average) q.value ? known += q.weight * *q.value : left += q.weight;
    if (inside && known != 0.0) {  // o que fixou está em US$: em reais, pelo dólar a termo da própria superfície
        const auto C = m.smiles.find(f.scalar), c = m.smiles.find(usd);
        if (C != m.smiles.end() && c != m.smiles.end()) known *= C->second.forward(p.years) / c->second.forward(p.years);
    }
    if (left > 0.0) p.strike = (f.strike - known) / left;
    if (!(p.strike > 0.0)) return std::nullopt;  // o que fixou já decidiu o exercício
    return p;
}
inline double smile_scale(const GenericMarket& m, const GenericFlow& f) {
    const auto p = smile_point(m, f);
    const auto it = p ? m.smiles.find(p->key) : m.smiles.end();
    return it == m.smiles.end() ? 1.0 : it->second.ratio(p->strike, p->years);
}

// Perna CDI com principal. Em cada período [S,T], com saldo N e tau = T - S, paga em T
//     N ( A g - 1 + a ) + amortização,    A = e^{leverage * int_S^T r}
//     Compounded (padrão)  g = (1 + spread)^tau,  a = 0            "CDI + s% a.a." exponencial
//     Additive             g = 1,                 a = spread * tau
//  O percentual do CDI de contrato multiplica a taxa DIÁRIA: 1 + p((1+cdi)^{1/252} - 1). Aqui ele
//  é o expoente, que difere em ~ p(p-1)/2 r_dia^2 por dia (< 0,01 bp ao ano para p entre 0,8 e 1,2).
enum class CdiSpread { Compounded, Additive };
struct GenericCdiLeg {
    double notional = 0.0;          // com sinal: + recebemos. É o saldo no início da perna
    std::vector<double> pay_dates;  // as que já passaram (<= 0) só descontam a amortização
    double accrued = 1.0;           // A acumulado do período corrente até hoje (fixings; SEM o spread)
    double leverage = 1.0;
    double spread = 0.0;
    CdiSpread spread_kind = CdiSpread::Compounded;
    double start = 0.0;             // < 0: já iniciado (conta o tau do spread); > 0: início futuro
    std::vector<double> amort;      // por data de pagamento, > 0; vazio: tudo no fim
};

// Perna flutuante em taxa simples: SOFR diário ou Term SOFR, na moeda de `scalar`. Em cada período
// [S,E], com saldo N e alfa = basis * (E - S), paga em E, convertido pelo câmbio de E:
//     N ( R - 1 + spread * alfa ) + principal
//     tenor "1D"               R = prod_dias (1 + r_i d_i/360) = B_p(E)/B_p(S)        conhecido só em E
//     tenor "3M", "6M", ...    R = 1 + L alfa = P_p(u,S)/P_p(u,E),  u = S - fixing_lag dias úteis
//  p é a curva de projeção (`curve`); o desconto é a curva estrangeira f do câmbio. As duas precisam ter a
//  mesma base (p = f, ou uma derivada da outra): a diferença é determinística e E^{f,E}[R] = P_p(t,S)/P_p(t,E),
//  sem convexidade. Até o fixing as duas têm o MESMO valor. Depois, a taxa Term fica congelada, e a 1D
//  continua andando.
//  O período precisa ter o tamanho do tenor (senão haveria convexidade, que não é calculada). O primeiro
//  pode ser mais curto: a taxa sai da curva para o prazo quebrado.
//  Sem lookback nem atraso de pagamento.
//  CAP E FLOOR (`option`). Cada período paga em E, no lugar da taxa,   N max( +-(R - K'), 0 ),   sem spread nem principal:
//     K' = 1 + strike * alfa  (taxa simples)   ou   (1 + strike)^(E - S)  (compounded_strike: a convenção do CDI)
//  ln R é gaussiano com variância conhecida, então a fórmula de Black é EXATA no modelo, inclusive com desconto e câmbio
//  aleatórios. CDI: curve = curva do numerário, scalar vazio, tenor "1D". Ver docs/conceitos/cap_floor.md
enum class RateOption { None, Cap, Floor };
struct GenericFloatLeg {
    std::string curve;               // projeção
    std::string scalar;              // câmbio (vazio: moeda do numerário)
    double notional = 0.0;           // na moeda da perna; + recebemos. É o saldo no início
    std::string tenor = "1D";        // "1D" ou "nM" / "nY"
    std::vector<double> pay_dates;
    double start = 0.0;              // < 0: já iniciado
    double spread = 0.0;             // simples, na mesma contagem
    bool principal = true;           // paga a amortização e o saldo final
    int fixing_lag = 2;              // dias úteis entre o fixing e o início (só Term)
    double accrued = 1.0;            // 1D: fator acumulado do período corrente até hoje
    // Term: taxas já fixadas, na ordem de pay_dates. Fixing passado sem valor é erro, exceto num trade que
    // começa hoje ou depois: aí a taxa é a da curva de hoje.
    std::vector<std::optional<double>> fixings;
    std::vector<double> amort;       // como em GenericCdiLeg
    double basis = 365.0 / 360.0;    // ACT/360 por ano de 252 dias úteis
    std::vector<double> alpha;       // alfa exato de cada período; vazio: basis * (E - S)
    RateOption option = RateOption::None;
    double strike = 0.0;             // ao ano
    bool compounded_strike = false;
    double period_alpha(std::size_t j, double S, double E) const { return alpha.empty() ? basis * (E - S) : alpha[j]; }
};

// 0 para "1D"; senão, meses
inline int tenor_months(const std::string& s) {
    if (s == "1D") return 0;
    const bool digits = s.size() >= 2 && s.size() <= 3 && std::all_of(s.begin(), s.end() - 1, [](char c) { return c >= '0' && c <= '9'; });
    const int n = digits ? std::stoi(s.substr(0, s.size() - 1)) : 0;
    if (n < 1 || (s.back() != 'M' && s.back() != 'Y')) throw std::invalid_argument("tenor invalido: '" + s + "' (use 1D, 1M, 3M, 6M, 12M, ...)");
    return s.back() == 'Y' ? 12 * n : n;
}

// EXTINGUISHER: o trade acaba, sem mais pagamentos, quando a referência quebra. `recovery` é a fração do valor do
// trade paga na extinção. Ver docs/conceitos/extinguisher.md.
//   name vazio   a referência é a própria contraparte: usa a hazard do netting set
//   name         um terceiro, com a sua hazard. Trades com o mesmo nome acabam juntos
//   joint        parte dos defaults da contraparte que derrubam também a referência (choque comum). 0: independentes.
//                Limitada pela hazard da referência: ela não pode quebrar junto mais vezes do que quebra ao todo
// SALTO DO CÂMBIO NO DEFAULT (wrong-way risk). Quando alguém quebra, `scalar` salta para (1 + size) x o que valia.
// Antes disso ele deriva um pouco menos, para o forward de mercado não mudar: S_vivo(t) = S(t) exp(-size H(t)).
struct FxJump {
    std::string scalar;
    double size = 0.0;
    bool on() const { return size != 0.0; }
    bool operator==(const FxJump&) const = default;
};

struct Extinguisher {
    std::string name, rating;  // rating: o de onde set_engine tira a hazard de um terceiro
    double joint = 0.0, recovery = 0.0;
    StepCurve hazard{{}, {}};
    double lgd = 0.6;          // só para converter 1 bp de CDS em hazard
    FxJump fx_jump;            // no default do terceiro; o do cliente fica no netting set
    bool own() const { return name.empty(); }
};

// CDS: a hazard da referência é estocástica (uma curva do mercado, CurveRiskFactors::credit_of). O trade vale o que está nos
// fluxos enquanto ela vive, acaba quando ela quebra, e se ela quebrar JUNTO com o cliente passa a valer `payoff`.
//   joint   como em Extinguisher: parte dos defaults do cliente que derruba também a referência. É o wrong-way risk do CDS
//   payoff  a proteção, com sinal: +(1 - recuperação) x notional para quem comprou. Em `scalar`, se em moeda estrangeira
struct CreditReference {
    std::string curve;
    double joint = 0.0, payoff = 0.0;
    std::string scalar;
};

struct GenericTrade {
    std::string id;
    std::vector<GenericFlow> flows;
    std::vector<GenericCdiLeg> cdi;
    std::optional<Csa> csa;  // CSA próprio (sem valor: o do netting set, se houver)
    std::vector<GenericFloatLeg> floats;
    std::optional<Extinguisher> extinguisher;
    std::optional<CreditReference> reference;
};

// Margem inicial que NÓS postamos, segregada. Degraus: cada valor vale da sua data até a seguinte, e o último, até o fim da
// carteira. t em anos; a primeira data é hoje ou antes. Ver initial_margin.hpp
struct InitialMargin {
    std::vector<double> t, amount;
    std::vector<double> remuneration;  // o que ela rende a nós, como spread ao ano sobre a curva livre de risco
    std::string pair;                  // câmbio da moeda de `amount` (vazio: a do cálculo)
    bool operator==(const InitialMargin&) const = default;
};

struct GenericNettingSet {
    std::string id;
    std::vector<GenericTrade> trades;
    std::optional<Csa> csa;
    std::optional<double> balance;  // saldo de hoje no CSA do netting set (sem valor: o exigido em V(0))
    StepCurve hazard{{1, 3, 5, 10}, {0.02, 0.02, 0.02, 0.02, 0.02}};
    double lgd = 0.6;
    FxJump fx_jump;                 // no default da contraparte. Vale para todos os trades, com ou sem extinguisher
    std::vector<Extinguisher> references;  // terceiros que mexem no câmbio sem extinguir nada aqui: o "antes" de uma cotação
    std::optional<InitialMargin> margin;   // sem valor: não há margem inicial, e o MVA é zero
};

// Cada período de cada perna vira um trade sozinho: f(trade, indexador, pagamento, amortização). A soma deles é o
// trade. O principal que a perna de um período devolve no fim sai no fluxo ao lado, e sobra só a amortização.
template <class F>
void split_periods(const GenericTrade& t, const std::string& numeraire, F&& f) {
    auto periods = [](const auto& l, auto&& g) {  // g(período, início, saldo com sinal, amortização com sinal)
        double N = l.notional, S = l.start;
        for (std::size_t j = 0; j < l.pay_dates.size(); ++j) {
            const double am = !l.amort.empty() ? std::copysign(l.amort[j], l.notional) : j + 1 == l.pay_dates.size() ? N : 0.0;
            if (l.pay_dates[j] > 0.0) g(j, S, N, am);
            N -= am, S = l.pay_dates[j];
        }
    };
    auto piece = [&] {
        GenericTrade x;
        x.id = t.id, x.csa = t.csa, x.extinguisher = t.extinguisher, x.reference = t.reference;
        return x;
    };
    for (const auto& q : t.flows) {
        GenericTrade x = piece();
        x.flows = {q};
        f(std::move(x), !q.scalar.empty() ? q.scalar : q.curve == numeraire ? "PRE" : q.curve, q.t_pay, 0.0);
    }
    for (const auto& l : t.cdi)
        periods(l, [&](std::size_t j, double S, double N, double am) {
            GenericTrade x = piece();
            GenericCdiLeg one = l;
            one.notional = N, one.start = S, one.pay_dates = {l.pay_dates[j]}, one.amort.clear();
            if (S > 0.0) one.accrued = 1.0;
            x.cdi = {one};
            if (N != am) x.flows = {{numeraire, l.pay_dates[j], am - N, "", {}, {}}};
            f(std::move(x), std::string("CDI"), l.pay_dates[j], &l == t.cdi.data() ? std::fabs(am) : 0.0);
        });
    for (const auto& l : t.floats)
        periods(l, [&](std::size_t j, double S, double N, double am) {
            GenericTrade x = piece();
            GenericFloatLeg one = l;
            one.notional = N, one.start = S, one.pay_dates = {l.pay_dates[j]}, one.amort.clear();
            if (S > 0.0) one.accrued = 1.0;
            one.alpha = {l.period_alpha(j, S, l.pay_dates[j])};
            one.fixings.clear();
            if (j < l.fixings.size()) one.fixings = {l.fixings[j]};
            x.floats = {one};
            if (l.principal && N != am) x.flows = {{numeraire, l.pay_dates[j], am - N, l.scalar, {}, {}}};
            f(std::move(x), l.curve == numeraire ? std::string("CDI") : l.curve, l.pay_dates[j], 0.0);
        });
}

inline bool has_extinguisher(const GenericNettingSet& s) {
    return std::any_of(s.trades.begin(), s.trades.end(), [](const GenericTrade& t) { return t.extinguisher.has_value(); });
}
// O crédito muda os perfis de exposição, e não só os pesos? Então não basta reintegrar.
inline bool has_reference(const GenericNettingSet& s) {
    return std::any_of(s.trades.begin(), s.trades.end(), [](const GenericTrade& t) { return t.reference.has_value(); });
}
inline bool credit_dependent(const GenericNettingSet& s) { return s.fx_jump.on() || !s.references.empty() || has_extinguisher(s) || has_reference(s); }

}  // namespace qf::xa::gmc
