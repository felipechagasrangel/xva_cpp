#pragma once
// =============================================================================
//  Hull-White 1 fator, com simulação EXATA
// =============================================================================
//
//   r(t) = x(t) + alpha(t),     dx = -a x dt + sigma dW,   x(0) = 0
//
// alpha(t) é escolhido para reproduzir a curva inicial P^M(0,t). Não
// precisamos calculá-lo explicitamente: tudo sai em termos de P^M e de
//
//   V(dt) = Var( integral_t^{t+dt} x(s) ds | x(t) )
//         = sigma^2/a^2 * [ dt - 2 B(dt) + (1 - e^{-2 a dt}) / (2a) ],
//   B(dt) = (1 - e^{-a dt}) / a.
//
// Estado simulado em cada data: x(t) e I(t) = integral_0^t x(s) ds. O par
// (x, I) é normal bivariado, e a transição entre datas é exata:
//
//   x(t+dt) = e^{-a dt} x(t)            + eps1
//   I(t+dt) = I(t) + B(dt) x(t)         + eps2
//   Var eps1 = sigma^2 (1 - e^{-2 a dt}) / (2a),   Var eps2 = V(dt),
//   Cov      = sigma^2 B(dt)^2 / 2
//
// Daí saem as observáveis (medida neutra ao risco, numerário = conta corrente):
//
//   numerário  beta(t) = exp(I(t) + V(t)/2) / P^M(0,t)
//   bond       P(t,T)  = P^M(0,T)/P^M(0,t) * exp( -B(T-t) x(t)
//                                + [V(T-t) - V(T) + V(t)] / 2 )
//
// Entradas do AAD: as taxas zero dos vértices da curva, a e sigma.
//
// O que é pré-calculado em init() (antes da marca da fita): fatores de
// decaimento, Cholesky 2x2 de cada passo e os coeficientes C e B de cada bond
// pedido pelo produto. Esses nós são gravados UMA vez e reutilizados por todos
// os caminhos. O caminho em si grava só ~6 nós por passo e ~4 por bond.

#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#include "aad/number.hpp"
#include "qf/curve.hpp"
#include "qf/scenario.hpp"

namespace qf {

template <class T>
class HullWhite;

struct HullWhiteParams {
    std::vector<double> pillars;  // vértices da curva (anos)
    std::vector<double> zeros;    // taxas zero contínuas
    double a = 0.03;              // reversão à média
    double sigma = 0.01;          // vol normal da taxa curta

    template <class T>
    using Model = HullWhite<T>;

    // Vetor de parâmetros na MESMA ordem de HullWhite::parameters().
    std::vector<double> flatten() const {
        std::vector<double> v = zeros;
        v.push_back(a);
        v.push_back(sigma);
        return v;
    }
    void unflatten(const std::vector<double>& v) {
        std::copy(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(zeros.size()), zeros.begin());
        a = v[zeros.size()];
        sigma = v[zeros.size() + 1];
    }
    std::vector<std::string> names() const {
        std::vector<std::string> n;
        char buf[32];
        for (double p : pillars) {
            std::snprintf(buf, sizeof(buf), "z(%gy)", p);
            n.emplace_back(buf);
        }
        n.emplace_back("a");
        n.emplace_back("sigma");
        return n;
    }
};

template <class T>
class HullWhite {
public:
    explicit HullWhite(const HullWhiteParams& p)
        : curve_(p.pillars, std::vector<T>(p.zeros.begin(), p.zeros.end())),
          a_(p.a),
          sigma_(p.sigma) {
        if (p.a < 1e-6) throw std::invalid_argument("HullWhite: a deve ser > 0");
    }
    // parameters() devolve ponteiros para membros: proibir cópia evita ponteiro pendurado.
    HullWhite(const HullWhite&) = delete;
    HullWhite& operator=(const HullWhite&) = delete;

    std::vector<T*> parameters() {
        std::vector<T*> v;
        for (auto& z : curve_.zeros()) v.push_back(&z);
        v.push_back(&a_);
        v.push_back(&sigma_);
        return v;
    }

    void init(const std::vector<double>& timeline, const std::vector<SampleDef>& defline) {
        if (defline.size() != timeline.size())
            throw std::invalid_argument("HullWhite: timeline e defline com tamanhos diferentes");
        make_grid(timeline, grid_, event_index_);
        const std::size_t n = grid_.size();

        decay_.assign(n, T(0.0));
        bstep_.assign(n, T(0.0));
        l11_.assign(n, T(0.0));
        l21_.assign(n, T(0.0));
        l22_.assign(n, T(0.0));
        num_det_.assign(n, T(1.0));

        const T s2 = sigma_ * sigma_;
        for (std::size_t j = 1; j < n; ++j) {
            const double dt = grid_[j] - grid_[j - 1];
            const T e = aad::exp(-(a_ * dt));
            const T b = (1.0 - e) / a_;
            const T var_x = s2 * (1.0 - e * e) / (2.0 * a_);
            const T var_i = int_var(dt);
            const T cov = 0.5 * s2 * b * b;
            decay_[j] = e;
            bstep_[j] = b;
            l11_[j] = aad::sqrt(var_x);  // Cholesky 2x2
            l21_[j] = cov / l11_[j];
            l22_[j] = aad::sqrt(var_i - l21_[j] * l21_[j]);
        }
        for (std::size_t j = 1; j < n; ++j)
            num_det_[j] = aad::exp(0.5 * int_var(grid_[j])) / curve_.df(grid_[j]);

        const std::size_t ne = timeline.size();
        need_num_.assign(ne, false);
        disc_.assign(ne, {});
        libor_.assign(ne, {});
        for (std::size_t k = 0; k < ne; ++k) {
            const SampleDef& d = defline[k];
            if (d.spot || !d.forward_mats.empty())
                throw std::invalid_argument("HullWhite: o modelo nao simula spot/forward de ativo");
            const double t = grid_[event_index_[k]];
            need_num_[k] = d.numeraire;
            for (double m : d.discount_mats) disc_[k].push_back(bond_coef(t, m));
            for (const auto& [t1, t2] : d.libors)
                libor_[k].push_back({bond_coef(t, t1), bond_coef(t, t2), t2 - t1});
        }
    }

    std::size_t sim_dim() const { return 2 * (grid_.size() - 1); }

    // Chamado uma vez por caminho. `g` tem sim_dim() normais independentes.
    void generate_path(const double* g, Scenario<T>& path) const {
        T x(0.0), integral(0.0);
        std::size_t k = 0;
        const std::size_t ne = event_index_.size();
        for (std::size_t j = 0; j < grid_.size(); ++j) {
            if (j > 0) {
                const double z1 = g[2 * (j - 1)];
                const double z2 = g[2 * (j - 1) + 1];
                integral = integral + bstep_[j] * x + l21_[j] * z1 + l22_[j] * z2;  // usa x(t_{j-1})
                x = decay_[j] * x + l11_[j] * z1;
            }
            for (; k < ne && event_index_[k] == j; ++k) fill(path[k], k, j, x, integral);
        }
    }

    const ZeroCurve<T>& curve() const { return curve_; }

private:
    struct BondCoef {
        T c, b;  // P(t,T) = c * exp(-b * x(t))
    };
    struct LiborCoef {
        BondCoef p1, p2;
        double tau;
    };

    T bfun(double dt) const { return (1.0 - aad::exp(-(a_ * dt))) / a_; }

    T int_var(double dt) const {
        if (dt <= 0.0) return T(0.0);
        const T e1 = aad::exp(-(a_ * dt));
        const T b = (1.0 - e1) / a_;
        return sigma_ * sigma_ / (a_ * a_) * (dt - 2.0 * b + (1.0 - e1 * e1) / (2.0 * a_));
    }

    BondCoef bond_coef(double t, double m) const {
        if (m < t) throw std::invalid_argument("HullWhite: bond com vencimento antes da data de observacao");
        if (m == t) return {T(1.0), T(0.0)};
        const T c = curve_.df(m) / curve_.df(t) *
                    aad::exp(0.5 * (int_var(m - t) - int_var(m) + int_var(t)));
        return {c, bfun(m - t)};
    }

    void fill(Sample<T>& s, std::size_t k, std::size_t j, const T& x, const T& integral) const {
        if (need_num_[k]) s.numeraire = num_det_[j] * aad::exp(integral);
        for (std::size_t m = 0; m < disc_[k].size(); ++m)
            s.discounts[m] = disc_[k][m].c * aad::exp(-(disc_[k][m].b * x));
        for (std::size_t l = 0; l < libor_[k].size(); ++l) {
            const LiborCoef& lc = libor_[k][l];
            const T p1 = lc.p1.c * aad::exp(-(lc.p1.b * x));
            const T p2 = lc.p2.c * aad::exp(-(lc.p2.b * x));
            s.libors[l] = (p1 / p2 - 1.0) / lc.tau;
        }
    }

    ZeroCurve<T> curve_;
    T a_, sigma_;

    std::vector<double> grid_;
    std::vector<std::size_t> event_index_;
    std::vector<T> decay_, bstep_, l11_, l21_, l22_, num_det_;
    std::vector<bool> need_num_;
    std::vector<std::vector<BondCoef>> disc_;
    std::vector<std::vector<LiborCoef>> libor_;
};

}  // namespace qf
