#pragma once
// Produtos de juros, para usar com Hull-White.
//
// Convenção dos payoffs (vale para todos os produtos): payoff() devolve a
// soma dos fluxos JÁ DIVIDIDOS PELO NUMERÁRIO. O preço é simplesmente a média
// dos payoffs:   PV = E[ sum_i CF_i / N(t_i) ].
//
// Um fluxo pago em T_pay e conhecido em t (fixing) vale em t:
//     CF * P(t, T_pay)
// Por isso o produto só precisa de eventos nas datas de fixing, sem datas
// extras de pagamento.
//
// Simplificações didáticas: não há calendários nem day count. tau = T_i - T_{i-1}
// em anos, e as duas pernas do swap têm a mesma frequência.

#include <cmath>
#include <stdexcept>
#include <vector>

#include "aad/number.hpp"
#include "qf/scenario.hpp"

namespace qf {

inline std::vector<double> make_schedule(double start, double end, double period) {
    const double n_real = (end - start) / period;
    const long n = std::lround(n_real);
    if (n < 1 || std::fabs(n_real - static_cast<double>(n)) > 1e-9)
        throw std::invalid_argument("make_schedule: (end - start) deve ser multiplo de period");
    std::vector<double> s(static_cast<std::size_t>(n) + 1);
    for (std::size_t i = 0; i < s.size(); ++i) s[i] = start + static_cast<double>(i) * period;
    s.back() = end;
    return s;
}

// Base comum: um evento por período, no início (fixing). Em cada evento o
// produto observa numerário, P(T_i, T_{i+1}) e L(T_i; T_i, T_{i+1}).
class FloatingPeriods {
public:
    FloatingPeriods(double start, double end, double period)
        : sched_(make_schedule(start, end, period)) {
        for (std::size_t i = 0; i + 1 < sched_.size(); ++i) {
            timeline_.push_back(sched_[i]);
            SampleDef d;
            d.numeraire = true;
            d.discount_mats = {sched_[i + 1]};
            d.libors = {{sched_[i], sched_[i + 1]}};
            defline_.push_back(d);
        }
    }
    const std::vector<double>& timeline() const { return timeline_; }
    const std::vector<SampleDef>& defline() const { return defline_; }
    const std::vector<double>& schedule() const { return sched_; }

protected:
    std::vector<double> sched_, timeline_;
    std::vector<SampleDef> defline_;
};

// Swap pagador (payer = paga fixo, recebe flutuante) ou recebedor.
class Swap : public FloatingPeriods {
public:
    Swap(double start, double end, double period, double fixed_rate, double notional,
         bool payer = true)
        : FloatingPeriods(start, end, period),
          fixed_(fixed_rate),
          notional_(notional),
          sign_(payer ? 1.0 : -1.0) {}

    template <class T>
    T payoff(const Scenario<T>& path) const {
        T v(0.0);
        for (std::size_t i = 0; i < timeline_.size(); ++i) {
            const Sample<T>& s = path[i];
            const double tau = sched_[i + 1] - sched_[i];
            v += tau * (s.libors[0] - fixed_) * s.discounts[0] / s.numeraire;
        }
        return (sign_ * notional_) * v;
    }

    double fixed_rate() const { return fixed_; }
    double notional() const { return notional_; }
    double sign() const { return sign_; }

private:
    double fixed_, notional_, sign_;
};

// Cap = soma de caplets  N tau (L - K)^+, pagos no fim de cada período.
// O primeiro período deve começar em t > 0. Um caplet com fixing em 0 seria
// determinístico, e a fórmula fechada dele teria vol zero.
class Cap : public FloatingPeriods {
public:
    Cap(double start, double end, double period, double strike, double notional)
        : FloatingPeriods(start, end, period), strike_(strike), notional_(notional) {
        if (start <= 0.0) throw std::invalid_argument("Cap: start deve ser > 0");
    }

    template <class T>
    T payoff(const Scenario<T>& path) const {
        T v(0.0);
        for (std::size_t i = 0; i < timeline_.size(); ++i) {
            const Sample<T>& s = path[i];
            const double tau = sched_[i + 1] - sched_[i];
            v += tau * aad::positive_part(s.libors[0] - strike_) * s.discounts[0] / s.numeraire;
        }
        return notional_ * v;
    }

    double strike() const { return strike_; }
    double notional() const { return notional_; }

private:
    double strike_, notional_;
};

}  // namespace qf
