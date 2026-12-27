#pragma once
// MONTAGEM DE TRADES COMUNS: swap, SOFR, cap e floor, inflação, NDF, opções e asiáticas.

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "qf/xasset/gmc/trades.hpp"

namespace qf::xa::gmc {

namespace detail {
inline std::vector<double> schedule(double T, double period) {  // de T para trás
    std::vector<double> d;
    for (double t = T; t > 1e-9; t -= period) d.push_back(t);
    std::reverse(d.begin(), d.end());
    return d;
}
}  // namespace detail

// Pré com cupons (taxa anual exponencial) contra CDI pago nas mesmas datas
inline GenericTrade fixed_vs_cdi(std::string id, const std::string& dom, double rate, double T, double notional,
                                 bool receive_fixed, double period = 0.5, double cdi_accrued = 1.0) {
    GenericTrade t;
    t.id = std::move(id);
    const double s = receive_fixed ? 1.0 : -1.0, cpn = std::pow(1.0 + rate, period) - 1.0;
    const auto dates = detail::schedule(T, period);
    for (double d : dates) t.flows.push_back({dom, d, s * notional * (cpn + (d == dates.back() ? 1.0 : 0.0)), "", {}, {}});
    t.cdi.push_back({-s * notional, dates, cdi_accrued});
    return t;
}

// Fluxos fixos em moeda estrangeira (principal em unidades da moeda) contra CDI sobre notional_dom
inline GenericTrade foreign_vs_cdi(std::string id, const std::string& dom, const std::string& fx, double rate, double T,
                                   double notional_for, double notional_dom, bool receive_foreign, double period = 0.5) {
    GenericTrade t;
    t.id = std::move(id);
    const double s = receive_foreign ? 1.0 : -1.0;
    const auto dates = detail::schedule(T, period);
    for (double d : dates)
        t.flows.push_back({dom, d, s * notional_for * (rate * period + (d == dates.back() ? 1.0 : 0.0)), fx, {}, {}});
    t.cdi.push_back({-s * notional_dom, dates, 1.0});
    return t;
}

// SOFR (tenor "1D") ou Term SOFR ("3M", "6M", ...) + spread, com principal em moeda estrangeira, contra CDI
// sobre notional_dom. A perna Term paga a cada tenor; a 1D, a cada `period`.
inline GenericTrade sofr_vs_cdi(std::string id, const std::string& curve, const std::string& fx, const std::string& tenor,
                                double spread, double T, double notional_for, double notional_dom, bool receive_sofr,
                                double period = 0.5, int fixing_lag = 2) {
    GenericTrade t;
    t.id = std::move(id);
    const double s = receive_sofr ? 1.0 : -1.0;
    const int m = tenor_months(tenor);
    GenericFloatLeg l;
    l.curve = curve, l.scalar = fx, l.tenor = tenor, l.spread = spread, l.fixing_lag = fixing_lag;
    l.notional = s * notional_for;
    l.pay_dates = detail::schedule(T, m ? m / 12.0 : period);
    t.cdi.push_back({-s * notional_dom, l.pay_dates, 1.0});
    t.floats.push_back(std::move(l));
    return t;
}

// Cap (paga se o CDI passar do strike) ou floor (se ficar abaixo) sobre o CDI acumulado de cada período. `period` = T: um
// pagamento só, no fim, como a opção de IDI. strike ao ano, exponencial. notional > 0: compramos
inline GenericTrade cdi_option(std::string id, const std::string& dom, RateOption kind, double strike, double T, double notional, double period) {
    GenericTrade t;
    t.id = std::move(id);
    GenericFloatLeg l;
    l.curve = dom, l.notional = notional, l.pay_dates = detail::schedule(T, period), l.principal = false;
    l.option = kind, l.strike = strike, l.compounded_strike = true;
    t.floats.push_back(std::move(l));
    return t;
}
// Cap ou floor sobre SOFR, em moeda estrangeira. Term ("3M", ...): o primeiro período fica de fora, como no mercado, porque
// a taxa dele é a de hoje. "1D": taxa acumulada no período, desde o primeiro
inline GenericTrade sofr_option(std::string id, const std::string& curve, const std::string& fx, const std::string& tenor, RateOption kind,
                                double strike, double T, double notional_for, double period = 0.25, int fixing_lag = 2) {
    GenericTrade t;
    t.id = std::move(id);
    const int m = tenor_months(tenor);
    GenericFloatLeg l;
    l.curve = curve, l.scalar = fx, l.tenor = tenor, l.fixing_lag = fixing_lag, l.notional = notional_for, l.principal = false;
    l.pay_dates = detail::schedule(T, m ? m / 12.0 : period);
    l.option = kind, l.strike = strike;
    if (m) {
        if (l.pay_dates.size() < 2) throw std::invalid_argument("Trade " + t.id + ": cap ou floor de Term SOFR pede prazo maior que o tenor");
        l.start = l.pay_dates.front(), l.pay_dates.erase(l.pay_dates.begin());
    }
    t.floats.push_back(std::move(l));
    return t;
}

// Perna de inflação com principal, acrescentada a `t`. Em cada período l, com saldo N_l, cupom i e
// tau = (datas): paga N ( R (1+i)^tau - 1 ) + amortização, com R = I(fim)/I(início) se `reset`
// (IPCA Reset: o principal não acumula inflação), ou tudo vezes I(fim)/index_base (IPCA normal).
//   index_dates[l]: data do índice no fim do período l (com a defasagem). index_base: o índice de
//   hoje para o primeiro período (reset) ou o da contratação (sem reset).
struct InflationLeg {
    std::string dom, index;
    double notional = 0.0;  // com sinal: + recebemos
    double coupon = 0.0, start = 0.0, index_base = 1.0;
    std::vector<double> pay_dates, index_dates, amort;  // amort > 0; vazio: tudo no fim
    bool reset = true;
};
inline void add_inflation_leg(GenericTrade& t, const InflationLeg& l) {
    if (l.index_dates.size() != l.pay_dates.size() || (!l.amort.empty() && l.amort.size() != l.pay_dates.size()))
        throw std::invalid_argument("Trade " + t.id + ": perna de inflacao com vetores de tamanhos diferentes");
    const double sign = l.notional < 0.0 ? -1.0 : 1.0;
    double N = std::fabs(l.notional), S = l.start;
    for (std::size_t j = 0; j < l.pay_dates.size(); ++j) {
        const double T = l.pay_dates[j], g = std::pow(1.0 + l.coupon, T - S);
        const double am = j + 1 == l.pay_dates.size() ? N : l.amort.empty() ? 0.0 : l.amort[j];
        GenericFlow f{l.dom, T, 0.0, l.index, l.index_dates[j], {}};
        if (l.reset) {
            f.amount = sign * N * g;
            if (j == 0) f.reset_fixing = l.index_base; else f.t_reset = l.index_dates[j - 1];
            t.flows.push_back(f);
            t.flows.push_back({l.dom, T, sign * (am - N), "", {}, {}});
        } else {
            f.amount = sign * (N * (g - 1.0) + am) / l.index_base;
            t.flows.push_back(f);
        }
        N -= am;
        S = T;
    }
}

// quantity * (S(T_fix) - K), pago em T_pay
inline GenericTrade forward_on(std::string id, const std::string& dom, const std::string& asset, double K, double T_fix,
                               double T_pay, double quantity) {
    GenericTrade t;
    t.id = std::move(id);
    t.flows.push_back({dom, T_pay, quantity, asset, T_fix, {}});
    t.flows.push_back({dom, T_pay, -quantity * K, "", {}, {}});
    return t;
}

inline GenericTrade option_on(std::string id, const std::string& dom, const std::string& asset, double K, double T,
                              double quantity, bool call) {
    GenericTrade t;
    t.id = std::move(id);
    t.flows.push_back({dom, T, quantity, asset, {}, {}, true, K, call});
    return t;
}

// Europeia com o fixing antes do pagamento, como no NDF: quantity * max( +-(S(T_fix) - K), 0 ) em T_pay
inline GenericTrade european_on(std::string id, const std::string& dom, const std::string& asset, double K, double T_fix, double T_pay, double quantity, bool call) {
    GenericTrade t = option_on(std::move(id), dom, asset, K, T_pay, quantity, call);
    t.flows[0].t_fix = T_fix;
    return t;
}
// Lookback. Sem K: strike flutuante. `extreme`: o máximo ou mínimo já observado, se o período começou antes de hoje
inline GenericTrade lookback_on(std::string id, const std::string& dom, const std::string& asset, std::optional<double> K, bool daily, double T_fix, double T_pay, double quantity, bool call, double extreme = 0.0) {
    GenericTrade t = european_on(std::move(id), dom, asset, K.value_or(0.0), T_fix, T_pay, quantity, call);
    t.flows[0].floating_strike = !K;
    t.flows[0].lookback = Lookback{daily, extreme};
    return t;
}
// Americana: exercício em qualquer dia até T_fix, pago com o mesmo atraso do vencimento (T_pay - T_fix)
inline GenericTrade american_on(std::string id, const std::string& dom, const std::string& asset, double K, double T_fix, double T_pay, double quantity, bool call) {
    GenericTrade t = european_on(std::move(id), dom, asset, K, T_fix, T_pay, quantity, call);
    t.flows[0].american = true;
    return t;
}
// Knock-in ou knock-out. O nível acima do câmbio de `spot` é barreira de alta; abaixo, de baixa
inline GenericTrade barrier_on(std::string id, const std::string& dom, const std::string& asset, double K, double level, double spot, bool in, bool daily, double T_fix, double T_pay, double quantity, bool call) {
    if (!(level > 0.0) || level == spot) throw std::invalid_argument(id + ": barreira > 0 e diferente do cambio de hoje");
    GenericTrade t = european_on(std::move(id), dom, asset, K, T_fix, T_pay, quantity, call);
    t.flows[0].barrier = Barrier{level, level > spot, in, daily, false};
    return t;
}
// quantity > 0: compra a call de K_call e vende a put de K_put, como um NDF comprado que não se mexe entre os dois strikes
inline GenericTrade collar_on(std::string id, const std::string& dom, const std::string& asset, double K_put, double K_call, double T_fix, double T_pay, double quantity) {
    GenericTrade t = european_on(std::move(id), dom, asset, K_call, T_fix, T_pay, quantity, true);
    t.flows.push_back(european_on("", dom, asset, K_put, T_fix, T_pay, -quantity, false).flows[0]);
    return t;
}
// Call spread: compra a call de K_low e vende a de K_high. Put spread: compra a put de K_high e vende a de K_low
inline GenericTrade spread_on(std::string id, const std::string& dom, const std::string& asset, double K_low, double K_high, double T_fix, double T_pay, double quantity, bool call) {
    GenericTrade t = european_on(std::move(id), dom, asset, call ? K_low : K_high, T_fix, T_pay, quantity, call);
    t.flows.push_back(european_on("", dom, asset, call ? K_high : K_low, T_fix, T_pay, -quantity, call).flows[0]);
    return t;
}
// Digital: `cash` se S(T_fix) passar de K (call) ou ficar abaixo (put). É um spread estreito, centrado em K e com largura
// `width` (fração de K): com smile, cada ponta usa a sua vol e o preço pega a inclinação, que N(d2) com uma vol só perde.
// O payoff fica contínuo, e a derivada existe também depois do fixing. Ver docs/conceitos/opcoes_de_cambio.md
inline GenericTrade digital_on(std::string id, const std::string& dom, const std::string& asset, double K, double T_fix, double T_pay, double cash, bool call, double width = 0.01) {
    if (!(width > 0.0 && width < 1.0)) throw std::invalid_argument("Trade " + id + ": largura da digital entre 0 e 1");
    return spread_on(std::move(id), dom, asset, K * (1.0 - 0.5 * width), K * (1.0 + 0.5 * width), T_fix, T_pay, cash / (K * width), call);
}

// Média simples dos `n` dias úteis que terminam em T_last. n = 1: só o último dia (o NDF comum)
inline std::vector<AverageFixing> daily_average(double T_last, int n) {
    const int last = static_cast<int>(std::lround(T_last * kDaysPerYear));
    if (n < 1 || n > last) throw std::invalid_argument("media: de 1 dia ate o prazo do fixing");
    std::vector<AverageFixing> a;
    for (int d = last - n + 1; d <= last; ++d) a.push_back({d / double(kDaysPerYear), 1.0 / n, {}});
    return a;
}
// NDF asiático: quantity * (A - K)
inline GenericTrade asian_forward_on(std::string id, const std::string& dom, const std::string& asset, double K,
                                     std::vector<AverageFixing> average, double T_pay, double quantity) {
    GenericTrade t;
    t.id = std::move(id);
    GenericFlow f{dom, T_pay, quantity, asset, {}, {}};
    f.average = std::move(average);
    t.flows = {std::move(f), {dom, T_pay, -quantity * K, "", {}, {}}};
    return t;
}
// Strike flutuante: quantity * (S(T_fix) - A)
inline GenericTrade asian_floating_forward_on(std::string id, const std::string& dom, const std::string& asset, double T_fix,
                                              std::vector<AverageFixing> average, double T_pay, double quantity) {
    GenericTrade t;
    t.id = std::move(id);
    GenericFlow f{dom, T_pay, -quantity, asset, {}, {}};
    f.average = std::move(average);
    t.flows = {{dom, T_pay, quantity, asset, T_fix, {}}, std::move(f)};
    return t;
}
// Opção sobre a média: quantity * max( +-(A - K), 0 )
inline GenericTrade asian_option_on(std::string id, const std::string& dom, const std::string& asset, double K,
                                    std::vector<AverageFixing> average, double T_pay, double quantity, bool call) {
    GenericTrade t;
    t.id = std::move(id);
    GenericFlow f{dom, T_pay, quantity, asset, {}, {}, true, K, call};
    f.average = std::move(average);
    t.flows = {std::move(f)};
    return t;
}
// Strike flutuante. call: quantity * max( S(T_fix) - A, 0 );  put: quantity * max( A - S(T_fix), 0 )
inline GenericTrade asian_floating_option_on(std::string id, const std::string& dom, const std::string& asset, double T_fix,
                                             std::vector<AverageFixing> average, double T_pay, double quantity, bool call) {
    GenericTrade t = asian_option_on(std::move(id), dom, asset, 0.0, std::move(average), T_pay, quantity, call);
    t.flows[0].t_fix = T_fix, t.flows[0].floating_strike = true;
    return t;
}

}  // namespace qf::xa::gmc
