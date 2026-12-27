#pragma once
// =============================================================================
//  GBM (Black-Scholes), simulação exata em log
// =============================================================================
//
//   dS/S = (r - q) dt + sigma dW      (medida neutra ao risco doméstica)
//   ln S(t+dt) = ln S(t) + (r - q - sigma^2/2) dt + sigma sqrt(dt) Z
//
//   Ação:  r = juro doméstico, q = dividend yield
//   FX:    S = preço da moeda estrangeira em moeda doméstica (ex.: BRL por USD),
//          r = juro doméstico (BRL), q = juro estrangeiro (USD)
//
// Numerário = conta corrente doméstica e^{r t}.
// Observáveis: S(t), P(t,T) = e^{-r(T-t)}, F(t,T) = S(t) e^{(r-q)(T-t)}.
//
// Entradas do AAD: S0, r, q, sigma, que dão delta, rho, sensibilidade a q e vega.

#include <stdexcept>
#include <string>
#include <vector>

#include "aad/number.hpp"
#include "qf/scenario.hpp"

namespace qf {

template <class T>
class Gbm;

struct GbmParams {
    double spot = 100.0;
    double rate = 0.05;
    double div = 0.0;
    double vol = 0.2;

    template <class T>
    using Model = Gbm<T>;

    std::vector<double> flatten() const { return {spot, rate, div, vol}; }
    void unflatten(const std::vector<double>& v) {
        spot = v[0];
        rate = v[1];
        div = v[2];
        vol = v[3];
    }
    std::vector<std::string> names() const { return {"S0", "r", "q", "sigma"}; }
};

template <class T>
class Gbm {
public:
    explicit Gbm(const GbmParams& p) : s0_(p.spot), r_(p.rate), q_(p.div), vol_(p.vol) {}
    Gbm(const Gbm&) = delete;
    Gbm& operator=(const Gbm&) = delete;

    std::vector<T*> parameters() { return {&s0_, &r_, &q_, &vol_}; }

    void init(const std::vector<double>& timeline, const std::vector<SampleDef>& defline) {
        if (defline.size() != timeline.size())
            throw std::invalid_argument("Gbm: timeline e defline com tamanhos diferentes");
        make_grid(timeline, grid_, event_index_);
        const std::size_t n = grid_.size();

        drift_.assign(n, T(0.0));
        stdev_.assign(n, T(0.0));
        num_det_.assign(n, T(1.0));
        const T mu = r_ - q_ - 0.5 * vol_ * vol_;
        for (std::size_t j = 1; j < n; ++j) {
            const double dt = grid_[j] - grid_[j - 1];
            drift_[j] = mu * dt;
            stdev_[j] = vol_ * std::sqrt(dt);
            num_det_[j] = aad::exp(r_ * grid_[j]);
        }
        log_s0_ = aad::log(s0_);

        const std::size_t ne = timeline.size();
        need_num_.assign(ne, false);
        disc_.assign(ne, {});
        fwd_.assign(ne, {});
        for (std::size_t k = 0; k < ne; ++k) {
            const SampleDef& d = defline[k];
            if (!d.libors.empty()) throw std::invalid_argument("Gbm: o modelo nao simula Libor");
            const double t = grid_[event_index_[k]];
            need_num_[k] = d.numeraire;
            for (double m : d.discount_mats) disc_[k].push_back(aad::exp(-(r_ * (m - t))));
            for (double m : d.forward_mats) fwd_[k].push_back(aad::exp((r_ - q_) * (m - t)));
        }
    }

    std::size_t sim_dim() const { return grid_.size() - 1; }

    void generate_path(const double* g, Scenario<T>& path) const {
        T log_s = log_s0_;
        std::size_t k = 0;
        const std::size_t ne = event_index_.size();
        for (std::size_t j = 0; j < grid_.size(); ++j) {
            if (j > 0) log_s = log_s + drift_[j] + stdev_[j] * g[j - 1];
            if (k >= ne || event_index_[k] != j) continue;
            const T s = (j == 0) ? s0_ : aad::exp(log_s);
            for (; k < ne && event_index_[k] == j; ++k) {
                Sample<T>& smp = path[k];
                if (need_num_[k]) smp.numeraire = num_det_[j];
                smp.spot = s;
                for (std::size_t m = 0; m < disc_[k].size(); ++m) smp.discounts[m] = disc_[k][m];
                for (std::size_t m = 0; m < fwd_[k].size(); ++m) smp.forwards[m] = s * fwd_[k][m];
            }
        }
    }

private:
    T s0_, r_, q_, vol_;
    T log_s0_{0.0};
    std::vector<double> grid_;
    std::vector<std::size_t> event_index_;
    std::vector<T> drift_, stdev_, num_det_;
    std::vector<bool> need_num_;
    std::vector<std::vector<T>> disc_, fwd_;
};

}  // namespace qf
