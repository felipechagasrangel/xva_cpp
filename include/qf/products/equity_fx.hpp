#pragma once
// Produtos sobre um ativo (ação ou câmbio), para usar com GBM.

#include <stdexcept>
#include <vector>

#include "aad/number.hpp"
#include "qf/scenario.hpp"

namespace qf {

// Call/put europeia com liquidação no vencimento.
class EuropeanOption {
public:
    EuropeanOption(double maturity, double strike, bool call, double notional = 1.0)
        : strike_(strike), notional_(notional), call_(call) {
        timeline_ = {maturity};
        SampleDef d;
        d.numeraire = true;
        d.spot = true;
        defline_ = {d};
    }
    const std::vector<double>& timeline() const { return timeline_; }
    const std::vector<SampleDef>& defline() const { return defline_; }

    template <class T>
    T payoff(const Scenario<T>& path) const {
        const Sample<T>& s = path[0];
        const T intrinsic = call_ ? s.spot - strike_ : strike_ - s.spot;
        return notional_ * aad::positive_part(intrinsic) / s.numeraire;
    }

    double maturity() const { return timeline_[0]; }
    double strike() const { return strike_; }
    bool is_call() const { return call_; }
    double notional() const { return notional_; }

private:
    std::vector<double> timeline_;
    std::vector<SampleDef> defline_;
    double strike_, notional_;
    bool call_;
};

// Asiática aritmética, com média de n fixings igualmente espaçados em (0, T].
// Não tem fórmula fechada, então aqui o Monte Carlo é necessário de verdade.
class AsianOption {
public:
    AsianOption(double maturity, std::size_t n_fixings, double strike, bool call,
                double notional = 1.0)
        : strike_(strike), notional_(notional), call_(call) {
        if (n_fixings == 0) throw std::invalid_argument("AsianOption: n_fixings >= 1");
        for (std::size_t i = 1; i <= n_fixings; ++i) {
            timeline_.push_back(maturity * static_cast<double>(i) / static_cast<double>(n_fixings));
            SampleDef d;
            d.numeraire = (i == n_fixings);  // só precisa do numerário no fim
            d.spot = true;
            defline_.push_back(d);
        }
    }
    const std::vector<double>& timeline() const { return timeline_; }
    const std::vector<SampleDef>& defline() const { return defline_; }

    template <class T>
    T payoff(const Scenario<T>& path) const {
        T sum(0.0);
        for (const auto& s : path) sum += s.spot;
        const T avg = sum / static_cast<double>(path.size());
        const T intrinsic = call_ ? avg - strike_ : strike_ - avg;
        return notional_ * aad::positive_part(intrinsic) / path.back().numeraire;
    }

private:
    std::vector<double> timeline_;
    std::vector<SampleDef> defline_;
    double strike_, notional_;
    bool call_;
};

// =============================================================================
//  NDF (non-deliverable forward), ex.: USD/BRL liquidado em USD
// =============================================================================
//
// Notional N em moeda estrangeira (USD), strike K em BRL por USD.
// No fixing T_f observa-se S = S(T_f) (no Brasil, a PTAX). O comprador de USD
// recebe em T_p (pagamento):
//
//      N * (S - K) / S    USD,      ou seja   N * (1 - K/S)  USD
//
// Valor em BRL no fixing: (valor em USD) * S * P_f(T_f, T_p) = A * F(T_f,T_p) * P_d(T_f,T_p),
// em que A = N (1 - K/S) e F = S P_f / P_d é o forward.
//
// Lição de numerário: em USD o payoff tem 1/S, e parece convexo. Em BRL vira
// N (S - K) P_f, que é LINEAR em S. Por isso o NDF não tem ajuste de
// convexidade e tem fórmula fechada.
class Ndf {
public:
    Ndf(double fixing, double payment, double strike, double notional_foreign,
        bool buy_foreign = true)
        : fixing_(fixing),
          payment_(payment),
          strike_(strike),
          notional_(notional_foreign),
          sign_(buy_foreign ? 1.0 : -1.0) {
        if (payment < fixing) throw std::invalid_argument("Ndf: pagamento antes do fixing");
        timeline_ = {fixing};
        SampleDef d;
        d.numeraire = true;
        d.spot = true;
        d.forward_mats = {payment};
        d.discount_mats = {payment};
        defline_ = {d};
    }
    const std::vector<double>& timeline() const { return timeline_; }
    const std::vector<SampleDef>& defline() const { return defline_; }

    // Valor em moeda DOMÉSTICA, dividido pelo numerário doméstico.
    template <class T>
    T payoff(const Scenario<T>& path) const {
        const Sample<T>& s = path[0];
        const T settle_foreign = (sign_ * notional_) * (1.0 - strike_ / s.spot);
        const T value_domestic = settle_foreign * s.forwards[0] * s.discounts[0];
        return value_domestic / s.numeraire;
    }

    double fixing() const { return fixing_; }
    double payment() const { return payment_; }
    double strike() const { return strike_; }
    double notional() const { return notional_; }
    double sign() const { return sign_; }

private:
    std::vector<double> timeline_;
    std::vector<SampleDef> defline_;
    double fixing_, payment_, strike_, notional_, sign_;
};

}  // namespace qf
