#pragma once
// =============================================================================
//  Swaps brasileiros sobre o cubo de cenários
// =============================================================================
//
// Os três trocam um ativo pela perna DI. Tudo é pago no vencimento T
// (convenção B3 de swap com troca final), com início em t0:
//
//   DI x Pré   :  N (1+K)^tau                    contra  N * fator CDI(t0, T)
//   DI x IPCA  :  N * I(T)/I(t0) * (1+c)^tau     contra  N * fator CDI(t0, T)
//   DI x USD   :  N * S(T)/S(t0) * (1 + c*dc/360) contra N * fator CDI(t0, T)
//
//   tau = T - t0 em anos (du/252 sem calendário); dc = 365 * tau.
//
// payoff() devolve o fluxo em T JÁ DESCONTADO até hoje (dividido pelo
// numerário), e o preço é a média. Note que
//
//   N * fator CDI(t0,T) * D(T) = N * [beta(T)/beta(t0)] / beta(T) = N * D(t0):
//
// a perna DI É o numerário, e no início (t0 = 0) ela vale exatamente N.
//
// ---- trades em andamento (t0 < 0) ------------------------------------------
//
// Num netting set real quase todo trade já começou: t0 < 0 (hoje é t = 0).
// O passado não é simulado, ele é DADO (fixings):
//
//   cdi_accrued   = fator CDI de t0 até hoje (ex.: 1,1350 se o DI rendeu 13,5%)
//   index_fixing  = I(t0) ou S(t0), o índice/câmbio na data de início
//
// e o futuro sai do cubo: fator CDI(t0, t) = cdi_accrued * beta(t)/beta(0).
//
// `receive_*` = true: recebe a perna fixa/indexada e paga DI ("ativo" no pré,
// no IPCA ou no dólar).

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

#include "qf/xasset/market.hpp"
#include "qf/xasset/scenarios.hpp"

namespace qf::xa {

namespace detail_swap {

// fator CDI de t0 até o passo `step` (t0 pode ser passado)
template <class T>
T di_factor(const ScenarioCube<T>& c, std::size_t sim, std::size_t step, double start, double accrued) {
    if (start < 0.0) return accrued * c.accrual(sim, 0, step);
    return c.accrual(sim, c.step_of(start), step);
}

// I(t0) ou S(t0): fixing (passado) ou o valor simulado (futuro)
template <class T>
T index_at_start(const ScenarioCube<T>& c, std::size_t sim, std::size_t m, double start, double fixing) {
    if (start < 0.0) {
        if (!(fixing > 0.0)) throw std::invalid_argument("swap em andamento (start < 0) exige index_fixing > 0");
        return T(fixing);
    }
    return c.spot(sim, c.step_of(start), m);
}

inline std::vector<double> swap_dates(double start, double maturity) {
    if (maturity <= 0.0) throw std::invalid_argument("swap ja vencido (maturity <= 0)");
    return {std::max(start, 0.0), maturity};
}

}  // namespace detail_swap

struct SwapDiPre {
    double start = 0.0, maturity = 1.0;
    double fixed_rate = 0.10;  // 252 exponencial
    double notional = 1e6;
    bool receive_fixed = true;
    double cdi_accrued = 1.0;  // fator CDI de start até hoje (só se start < 0)

    std::vector<double> dates() const { return detail_swap::swap_dates(start, maturity); }
    double tau() const { return maturity - start; }

    template <class T>
    T payoff(const ScenarioCube<T>& c, std::size_t sim) const {
        const std::size_t s1 = c.step_of(maturity);
        const double fixed = notional * std::pow(1.0 + fixed_rate, tau());
        const T di = notional * detail_swap::di_factor(c, sim, s1, start, cdi_accrued);
        const T v = (fixed - di) * c.discount(sim, s1);
        return receive_fixed ? v : -v;
    }

    // Valor em t (passo `step`, start <= t < T) do swap, em BRL, dado o cenário:
    //   N [(1+K)^tau P_DI(t,T) - fator CDI(t0, t)]
    // (a perna DI vale o que já acumulou: o que falta acumular até T vale 1 por real.)
    // Antes do início:  N [(1+K)^tau P_DI(t,T) - P_DI(t,t0)].
    template <class Pricer>
    double mtm(const ScenarioCube<double>& c, std::size_t sim, std::size_t step, const Pricer& p) const {
        const double t = c.time(step);
        if (t >= maturity) return 0.0;
        const double fixed = std::pow(1.0 + fixed_rate, tau()) * p.bond(c, sim, step, 0, maturity);
        const double di = t < start ? p.bond(c, sim, step, 0, start)
                                    : detail_swap::di_factor(c, sim, step, start, cdi_accrued);
        const double v = notional * (fixed - di);
        return receive_fixed ? v : -v;
    }
};

struct SwapDiIpca {
    double start = 0.0, maturity = 1.0;
    double coupon = 0.06;  // IPCA + cupom, 252 exponencial
    double notional = 1e6;
    std::size_t ipca = 1;  // índice do spot IPCA no Market
    bool receive_ipca = true;
    double cdi_accrued = 1.0;   // fator CDI de start até hoje (só se start < 0)
    double index_fixing = 0.0;  // I(t0) (só se start < 0)

    std::vector<double> dates() const { return detail_swap::swap_dates(start, maturity); }
    double tau() const { return maturity - start; }

    template <class T>
    T payoff(const ScenarioCube<T>& c, std::size_t sim) const {
        const std::size_t s1 = c.step_of(maturity);
        const T idx = c.spot(sim, s1, ipca) / detail_swap::index_at_start(c, sim, ipca, start, index_fixing);
        const T leg = notional * std::pow(1.0 + coupon, tau()) * idx;
        const T di = notional * detail_swap::di_factor(c, sim, s1, start, cdi_accrued);
        const T v = (leg - di) * c.discount(sim, s1);
        return receive_ipca ? v : -v;
    }

    // Valor em t (start <= t < T):  N [(1+c)^tau (I(t)/I(t0)) P_real(t,T) - fator CDI(t0,t)]
    // I(t) P_real(t,T) é o preço em BRL de receber I(T) em T (título real).
    template <class Pricer>
    double mtm(const ScenarioCube<double>& c, std::size_t sim, std::size_t step, const Pricer& p) const {
        const double t = c.time(step);
        if (t >= maturity) return 0.0;
        if (t < start) throw std::invalid_argument("SwapDiIpca::mtm: antes do inicio exige formula com convexidade");
        const int real = p.market().spots[ipca].foreign;  // do modelo de APREÇAMENTO
        const double i0 = detail_swap::index_at_start(c, sim, ipca, start, index_fixing);
        const double leg = std::pow(1.0 + coupon, tau()) * c.spot(sim, step, ipca) / i0 *
                           p.bond(c, sim, step, static_cast<std::size_t>(real), maturity);
        const double v = notional * (leg - detail_swap::di_factor(c, sim, step, start, cdi_accrued));
        return receive_ipca ? v : -v;
    }
};

struct SwapDiUsd {
    double start = 0.0, maturity = 1.0;
    double coupon = 0.05;    // cupom cambial, linear 360
    double notional = 1e6;   // em BRL
    std::size_t fx = 0;      // índice do spot USDBRL no Market
    bool receive_usd = true;
    double cdi_accrued = 1.0;   // fator CDI de start até hoje (só se start < 0)
    double index_fixing = 0.0;  // S(t0), a PTAX de início (só se start < 0)

    std::vector<double> dates() const { return detail_swap::swap_dates(start, maturity); }
    double tau() const { return maturity - start; }

    template <class T>
    T payoff(const ScenarioCube<T>& c, std::size_t sim) const {
        const std::size_t s1 = c.step_of(maturity);
        const T var = c.spot(sim, s1, fx) / detail_swap::index_at_start(c, sim, fx, start, index_fixing);
        const T leg = notional * (1.0 + coupon * tau() * 365.0 / 360.0) * var;
        const T di = notional * detail_swap::di_factor(c, sim, s1, start, cdi_accrued);
        const T v = (leg - di) * c.discount(sim, s1);
        return receive_usd ? v : -v;
    }

    // Valor em t (start <= t < T):  N [(1+c dc/360) (S(t)/S(t0)) P_cupom(t,T) - fator CDI(t0,t)]
    template <class Pricer>
    double mtm(const ScenarioCube<double>& c, std::size_t sim, std::size_t step, const Pricer& p) const {
        const double t = c.time(step);
        if (t >= maturity) return 0.0;
        if (t < start) throw std::invalid_argument("SwapDiUsd::mtm: antes do inicio exige formula com convexidade");
        const int cupom = p.market().spots[fx].foreign;  // do modelo de APREÇAMENTO
        const double s0 = detail_swap::index_at_start(c, sim, fx, start, index_fixing);
        const double leg = (1.0 + coupon * tau() * 365.0 / 360.0) * c.spot(sim, step, fx) / s0 *
                           p.bond(c, sim, step, static_cast<std::size_t>(cupom), maturity);
        const double v = notional * (leg - detail_swap::di_factor(c, sim, step, start, cdi_accrued));
        return receive_usd ? v : -v;
    }
};

// -----------------------------------------------------------------------------
//  Fórmulas fechadas (só onde elas não dependem do modelo)
// -----------------------------------------------------------------------------
//
//   DI x Pré  (qualquer t0):  N [(1+K)^tau P_DI(0,T) - P_DI(0,t0)]     (t0 > 0)
//                             N [(1+K)^tau P_DI(0,T) - fator CDI(t0,0)] (t0 <= 0)
//   DI x IPCA (t0 <= 0):      N [(1+c)^tau (I(0)/I(t0)) P_real(0,T) - fator CDI(t0,0)]
//   DI x USD  (t0 <= 0):      N [(1 + c dc/360) (S(0)/S(t0)) P_cupom(0,T) - fator CDI(t0,0)]
//
// Com t0 > 0 o IPCA e o USD precisam de E[D(t0) P_for(t0,T)], que depende das
// vols e das correlações: é a convexidade do forward-start (ver docs/conceitos/multifator_brl.md).

inline double df0(const Market& m, std::size_t curve, double t) { return make_curve(m.rates[curve]).df(t); }

inline double pv_analytic(const SwapDiPre& s, const Market& m) {
    const double di = s.start > 0.0 ? df0(m, 0, s.start) : (s.start < 0.0 ? s.cdi_accrued : 1.0);
    const double v = s.notional * (std::pow(1.0 + s.fixed_rate, s.tau()) * df0(m, 0, s.maturity) - di);
    return s.receive_fixed ? v : -v;
}

inline double pv_analytic(const SwapDiIpca& s, const Market& m) {
    if (s.start > 0.0) throw std::invalid_argument("pv_analytic: DI x IPCA so tem formula com t0 <= 0");
    const int real = m.spots.at(s.ipca).foreign;
    const double idx = s.start < 0.0 ? m.spots[s.ipca].spot / s.index_fixing : 1.0;
    const double di = s.start < 0.0 ? s.cdi_accrued : 1.0;
    const double v = s.notional * (std::pow(1.0 + s.coupon, s.tau()) * idx * df0(m, real, s.maturity) - di);
    return s.receive_ipca ? v : -v;
}

inline double pv_analytic(const SwapDiUsd& s, const Market& m) {
    if (s.start > 0.0) throw std::invalid_argument("pv_analytic: DI x USD so tem formula com t0 <= 0");
    const int cupom = m.spots.at(s.fx).foreign;
    const double var = s.start < 0.0 ? m.spots[s.fx].spot / s.index_fixing : 1.0;
    const double di = s.start < 0.0 ? s.cdi_accrued : 1.0;
    const double v =
        s.notional * ((1.0 + s.coupon * s.tau() * 365.0 / 360.0) * var * df0(m, cupom, s.maturity) - di);
    return s.receive_usd ? v : -v;
}

}  // namespace qf::xa

namespace qf::xa {

// ---- taxas par (swap de valor zero hoje, início em t0 = 0) -------------------
inline double par_rate(const SwapDiPre& s, const Market& m) {
    return std::pow(df0(m, 0, s.start) / df0(m, 0, s.maturity), 1.0 / s.tau()) - 1.0;
}
inline double par_rate(const SwapDiIpca& s, const Market& m) {
    return std::pow(1.0 / df0(m, m.spots.at(s.ipca).foreign, s.maturity), 1.0 / s.tau()) - 1.0;
}
inline double par_rate(const SwapDiUsd& s, const Market& m) {
    return (1.0 / df0(m, m.spots.at(s.fx).foreign, s.maturity) - 1.0) * 360.0 / (365.0 * s.tau());
}

}  // namespace qf::xa
