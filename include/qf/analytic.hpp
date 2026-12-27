#pragma once
// Fórmulas fechadas, todas templated em T.
//
// Servem para duas coisas:
//   1) conferir o preço do Monte Carlo;
//   2) conferir as sensibilidades: aad::gradient() nessas fórmulas dá as
//      derivadas EXATAS, que o AAD do Monte Carlo deve reproduzir dentro do
//      erro estatístico.

#include <cmath>

#include "aad/number.hpp"
#include "qf/curve.hpp"
#include "qf/products/equity_fx.hpp"
#include "qf/products/rates.hpp"

namespace qf {

// ---- Swap: não depende do modelo (só da curva) ------------------------------
//   PV = sign N sum_i tau_i (F_i - K) P(0, T_{i+1}),   F_i = (P_i/P_{i+1} - 1)/tau_i
template <class T>
T swap_pv_analytic(const ZeroCurve<T>& c, const Swap& s) {
    const auto& sch = s.schedule();
    T pv(0.0);
    for (std::size_t i = 0; i + 1 < sch.size(); ++i) {
        const double tau = sch[i + 1] - sch[i];
        const T p1 = c.df(sch[i]);
        const T p2 = c.df(sch[i + 1]);
        const T fwd = (p1 / p2 - 1.0) / tau;
        pv += tau * (fwd - s.fixed_rate()) * p2;
    }
    return (s.sign() * s.notional()) * pv;
}

// Taxa fixa que zera o swap: (P(T0) - P(Tn)) / anuidade
inline double par_rate(const ZeroCurve<double>& c, const std::vector<double>& sch) {
    double annuity = 0.0;
    for (std::size_t i = 0; i + 1 < sch.size(); ++i)
        annuity += (sch[i + 1] - sch[i]) * c.df(sch[i + 1]);
    return (c.df(sch.front()) - c.df(sch.back())) / annuity;
}

// ---- Cap no Hull-White: caplet = put sobre zero-coupon bond ---------------
// (Brigo & Mercurio, Interest Rate Models, eq. 3.41)
//   Caplet(T1,T2) = N (1 + K tau) ZBP(0, T1, T2, X),   X = 1/(1 + K tau)
//   ZBP = X P(0,T1) Phi(-h + sp) - P(0,T2) Phi(-h)
//   sp  = sigma sqrt((1 - e^{-2 a T1}) / (2a)) B(T1,T2)
//   h   = ln( P(0,T2) / (P(0,T1) X) ) / sp + sp/2
template <class T>
T cap_pv_analytic(const ZeroCurve<T>& c, const T& a, const T& sigma, const Cap& cap) {
    const auto& sch = cap.schedule();
    const double K = cap.strike();
    T pv(0.0);
    for (std::size_t i = 0; i + 1 < sch.size(); ++i) {
        const double t1 = sch[i], t2 = sch[i + 1], tau = t2 - t1;
        const double X = 1.0 / (1.0 + K * tau);
        const T p1 = c.df(t1);
        const T p2 = c.df(t2);
        const T b = (1.0 - aad::exp(-(a * tau))) / a;
        const T sp = sigma * aad::sqrt((1.0 - aad::exp(-2.0 * a * t1)) / (2.0 * a)) * b;
        const T h = aad::log(p2 / (p1 * X)) / sp + 0.5 * sp;
        const T zbp = X * p1 * aad::normal_cdf(sp - h) - p2 * aad::normal_cdf(-h);
        pv += (1.0 + K * tau) * zbp;
    }
    return cap.notional() * pv;
}

// ---- Black-Scholes com dividend yield (Merton) ------------------------------
template <class T>
T black_scholes(const T& spot, const T& r, const T& q, const T& vol, double strike,
                double maturity, bool call) {
    const T sd = vol * std::sqrt(maturity);
    const T fwd = spot * aad::exp((r - q) * maturity);
    const T d1 = aad::log(fwd / strike) / sd + 0.5 * sd;
    const T d2 = d1 - sd;
    const T df = aad::exp(-(r * maturity));
    if (call) return df * (fwd * aad::normal_cdf(d1) - strike * aad::normal_cdf(d2));
    return df * (strike * aad::normal_cdf(-d2) - fwd * aad::normal_cdf(-d1));
}

// ---- NDF: PV doméstico = sign N P_f(T_f,T_p) (S0 e^{-q T_f} - K e^{-r T_f}) --------
template <class T>
T ndf_pv_analytic(const T& spot, const T& r, const T& q, const Ndf& n) {
    const double tf = n.fixing(), tp = n.payment();
    const T pf_lag = aad::exp(-(q * (tp - tf)));
    return (n.sign() * n.notional()) * pf_lag *
           (spot * aad::exp(-(q * tf)) - n.strike() * aad::exp(-(r * tf)));
}

}  // namespace qf
