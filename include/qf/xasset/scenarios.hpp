#pragma once
// =============================================================================
//  Gerador multifator + cubo de cenários
// =============================================================================
//
//  ScenarioGenerator<T>   recebe o Market (curvas, spots, vols, correlações),
//                         monta em init() tudo o que não depende do aleatório
//                         e gera caminhos.
//  ScenarioCube<T>        guarda os caminhos gerados, indexados por
//                         (simulação, passo da grade):
//                             discount(sim, step)  = D(0,t) = 1/beta(t)
//                             accrual(sim, s1, s2) = beta(t2)/beta(t1) (fator CDI)
//                             spot(sim, step, m)   = USDBRL, IPCA, ...
//                             x(sim, step, k)      = estado do HW da curva k
//                             bond(sim, step, k, T)= P_k(t, T)
//
// ---- Dinâmica (medida neutra ao risco DOMÉSTICA, numerário = conta DI) -------
//
//   Curva k:  r_k(t) = x_k(t) + phi_k(t)          (phi_k ajusta a curva inicial)
//             dx_k = (-a_k x_k + shift_k) dt + sigma_k dW_k
//             shift_k = -rho(k,S) sigma_k vol_S  (neutra, curva estrangeira de S: quanto)
//             shift_k = theta_k                  (medida real)
//   Spot m:   d ln S = (drift do modo - vol^2/2) dt + vol(t) dW_S   (ver market.hpp)
//
// ---- Simulação EXATA com correlação ----------------------------------------
//
// Num passo de tamanho D, o estado (x_k, I_k = integral de x_k, ln S_m) evolui
// como uma normal multivariada:
//
//   x_k'  = e^{-a D} x_k            + mux_k + eps^x_k
//   I_k'  = I_k + B_k(D) x_k        + muI_k + eps^I_k
//   lnS'  = lnS + [int r_dom] - [int r_for] - vol^2 D/2 + eta_m
//
// Os ruídos (eps^x, eps^I, eta) são integrais estocásticas  int f(u) dW  com
// f = sigma e^{-a u}, sigma B(u) ou vol. A covariância de dois deles é
//
//   Cov = rho(drivers) * int_0^D f_i(u) f_j(u) du        (fechado: exponenciais)
//
// e a Cholesky DESSA matriz (2R+M x 2R+M, uma por passo) gera os ruídos
// correlacionados. Quando D -> 0 ela se reduz à Cholesky da matriz de
// correlação dos brownianos, que é o esquema de Euler usual. Como a transição é
// exata, não há viés de discretização: a grade pode ter só as datas de fluxo.
//
// Tudo isso (decaimentos, drifts, covariâncias, Choleskys) é feito em init().
// No AAD, fica ANTES da marca: gravado uma vez, propagado uma vez.

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <vector>

#include "aad/number.hpp"
#include "qf/curve.hpp"
#include "qf/xasset/linalg.hpp"
#include "qf/xasset/market.hpp"

namespace qf::xa {

template <class T>
class ScenarioCube;

template <class T>
class ScenarioGenerator {
public:
    explicit ScenarioGenerator(const Market& m) : mkt_(m) {
        m.validate();
        R_ = m.n_rates();
        M_ = m.n_spots();
        D_ = R_ + M_;
        n_ = 2 * R_ + M_;
        for (const auto& r : m.rates) {
            RateT p;
            p.rates.assign(r.rates.begin(), r.rates.end());
            p.a = r.a;
            p.sigma = r.sigma;
            p.theta = r.theta;
            r_.push_back(std::move(p));
        }
        for (const auto& s : m.spots) {
            SpotT p;
            p.spot = s.spot;
            if (s.has_term_vol())
                p.vols.assign(s.vol_term.begin(), s.vol_term.end());
            else
                p.vols = {T(s.vol)};
            p.carry = s.carry;
            p.mu = s.mu;
            s_.push_back(std::move(p));
            foreign_.push_back(s.mode() == DriftMode::RateDifferential ? s.foreign : -1);
            mode_.push_back(s.mode());
        }
        for (std::size_t i = 0; i < D_; ++i)
            for (std::size_t j = i + 1; j < D_; ++j) rho_.push_back(T(m.corr[i][j]));
        for (std::size_t k = 0; k < R_; ++k) spot_of_foreign_.push_back(m.spot_of_foreign(k));
    }
    ScenarioGenerator(const ScenarioGenerator&) = delete;
    ScenarioGenerator& operator=(const ScenarioGenerator&) = delete;

    // Entradas do AAD, na mesma ordem de Market::flatten().
    std::vector<T*> parameters() {
        std::vector<T*> p;
        for (std::size_t k = 0; k < R_; ++k) {
            for (auto& v : r_[k].rates) p.push_back(&v);
            p.push_back(&r_[k].a);
            p.push_back(&r_[k].sigma);
            if (mkt_.real_world()) p.push_back(&r_[k].theta);
        }
        for (std::size_t m = 0; m < M_; ++m) {
            p.push_back(&s_[m].spot);
            for (auto& v : s_[m].vols) p.push_back(&v);
            if (mode_[m] == DriftMode::Carry) p.push_back(&s_[m].carry);
            if (mkt_.has_mu(mkt_.spots[m])) p.push_back(&s_[m].mu);
        }
        for (auto& r : rho_) p.push_back(&r);
        return p;
    }

    // -------------------------------------------------------------------------
    //  init: tudo o que só depende dos parâmetros. grid[0] precisa ser 0.
    // -------------------------------------------------------------------------
    void init(const std::vector<double>& grid) {
        if (grid.size() < 2 || grid[0] != 0.0)
            throw std::invalid_argument("ScenarioGenerator: a grade precisa comecar em 0 e ter 2+ pontos");
        for (std::size_t j = 1; j < grid.size(); ++j)
            if (!(grid[j] > grid[j - 1])) throw std::invalid_argument("ScenarioGenerator: grade nao crescente");
        grid_ = grid;
        const std::size_t G = grid.size();

        curves_.clear();
        for (std::size_t k = 0; k < R_; ++k) curves_.push_back(make_curve<T>(mkt_.rates[k], r_[k].rates));

        logP_.assign(R_, std::vector<T>(G));
        V_.assign(R_, std::vector<T>(G));
        for (std::size_t k = 0; k < R_; ++k)
            for (std::size_t j = 0; j < G; ++j) {
                logP_[k][j] = log_df0(k, grid[j]);
                V_[k][j] = V(k, grid[j]);
            }
        // D(t) = 1/beta(t) = exp(-I_dom(t) - numdet(t)),  numdet = V(t)/2 - ln P(0,t)
        numdet_.resize(G);
        for (std::size_t j = 0; j < G; ++j) numdet_[j] = 0.5 * V_[0][j] - logP_[0][j];

        log_s0_.clear();
        for (std::size_t m = 0; m < M_; ++m) log_s0_.push_back(aad::log(s_[m].spot));

        // Cada ruído é int_0^D f(u) dW_drv, com f = soma de c * exp(-p u).
        struct Term {
            T c, p;
            bool zero_rate;  // p == 0 estruturalmente (termo constante)
        };
        std::vector<std::vector<Term>> f(n_);
        std::vector<std::size_t> drv(n_);
        for (std::size_t k = 0; k < R_; ++k) {
            const T& a = r_[k].a;
            const T& s = r_[k].sigma;
            f[k] = {{s, a, false}};  // eps^x: sigma e^{-a u}
            drv[k] = k;
            const T sa = s / a;  // eps^I: sigma B(u) = sigma/a - sigma/a e^{-a u}
            f[R_ + k] = {{sa, T(0.0), true}, {-sa, a, false}};
            drv[R_ + k] = k;
        }
        for (std::size_t m = 0; m < M_; ++m) drv[2 * R_ + m] = R_ + m;  // eta: f = vol do passo

        const bool rw = mkt_.real_world();
        steps_.assign(G - 1, Step{});
        for (std::size_t j = 0; j + 1 < G; ++j) {
            const double dt = grid[j + 1] - grid[j];
            Step& st = steps_[j];

            // Vol de cada spot neste passo. A grade contém as trocas de faixa
            // (Market::vol_knots), então a vol é constante dentro do passo.
            std::vector<T> vol(M_);
            for (std::size_t m = 0; m < M_; ++m) {
                vol[m] = s_[m].vols[mkt_.spots[m].vol_bucket(grid[j])];
                f[2 * R_ + m] = {{vol[m], T(0.0), true}};
            }

            st.e.resize(R_);
            st.B.resize(R_);
            st.mux.resize(R_);
            st.muI.resize(R_);
            std::vector<T> Phi(R_);  // int_t^{t+D} phi_k
            for (std::size_t k = 0; k < R_; ++k) {
                const T& a = r_[k].a;
                st.e[k] = aad::exp(-a * dt);
                st.B[k] = (1.0 - st.e[k]) / a;
                // dx = (-a x + shift) dt + sigma dW, com
                //   shift = theta                       (medida real)
                //   shift = -rho(k,S) sigma_k vol_S     (neutra ao risco, curva estrangeira de S)
                T shift(0.0);
                if (rw) {
                    shift = r_[k].theta;
                } else {
                    const int m = spot_of_foreign_[k];
                    if (m >= 0 && mkt_.quanto_drift) shift = -(rho(k, R_ + m) * r_[k].sigma * vol[m]);
                }
                st.mux[k] = shift * st.B[k];
                st.muI[k] = shift * (dt - st.B[k]) / a;
                Phi[k] = logP_[k][j] - logP_[k][j + 1] + 0.5 * (V_[k][j + 1] - V_[k][j]);
            }

            // Parte determinística do passo de ln S, por modo de drift:
            //   RateDifferential:  [int r_dom] - [int r_for] - vol^2 D/2 (+ mu D na medida real)
            //   Carry:             [int r_dom] - carry D     - vol^2 D/2 (+ mu D na medida real)
            //   Constant:          mu D - vol^2 D/2 (- rho(S,FX) vol vol_FX D se quanto, neutra)
            // onde [int r_k] = Phi_k + muI_k + (parte aleatória, somada em generate).
            st.sdrift.resize(M_);
            for (std::size_t m = 0; m < M_; ++m) {
                T d = -0.5 * vol[m] * vol[m] * dt;
                switch (mode_[m]) {
                    case DriftMode::RateDifferential: {
                        const int fr = foreign_[m];
                        d = d + Phi[0] + st.muI[0] - Phi[fr] - st.muI[fr];
                        if (rw) d = d + s_[m].mu * dt;
                        break;
                    }
                    case DriftMode::Carry:
                        d = d + Phi[0] + st.muI[0] - s_[m].carry * dt;
                        if (rw) d = d + s_[m].mu * dt;
                        break;
                    default: {  // Constant
                        d = d + s_[m].mu * dt;
                        const int fx = mkt_.spots[m].quanto_fx;
                        if (!rw && fx >= 0) d = d - rho(R_ + m, R_ + fx) * vol[m] * vol[fx] * dt;
                        break;
                    }
                }
                st.sdrift[m] = d;
            }

            // Covariância dos ruídos do passo: int_0^D f_i(u) f_l(u) du.
            //
            // A fórmula fechada (soma de (1 - e^{-s D})/s) sofre cancelamento
            // catastrófico em passos curtos: a variância de eps^I é ~ sigma^2 D^3/3,
            // mas sai da diferença de termos ~ (sigma/a)^2 D. Com a = 0,005 e
            // D = 1e-3 o erro relativo passa de 100% e a Cholesky quebra. Por isso
            // a integral é feita por Gauss-Legendre (8 pontos por subintervalo,
            // subintervalos com a D <= 0,5): o erro relativo fica ~ eps/(a D) no
            // pior caso, e o resultado é exato em double para os passos usuais.
            static constexpr double gl_x[8] = {-0.9602898564975363, -0.7966664774136267, -0.5255324099163290,
                                               -0.1834346424956498, 0.1834346424956498,  0.5255324099163290,
                                               0.7966664774136267,  0.9602898564975363};
            static constexpr double gl_w[8] = {0.1012285362903763, 0.2223810344533745, 0.3137066458778873,
                                               0.3626837833783620, 0.3626837833783620, 0.3137066458778873,
                                               0.2223810344533745, 0.1012285362903763};
            double amax = 0.0;
            for (std::size_t k = 0; k < R_; ++k) amax = std::max(amax, value_of(r_[k].a));
            const std::size_t nsub = std::max<std::size_t>(1, static_cast<std::size_t>(std::ceil(amax * dt / 0.5)));
            const double hs = dt / static_cast<double>(nsub);
            std::vector<T> cov(n_ * n_, T(0.0));
            std::vector<T> fu(n_);
            for (std::size_t sI = 0; sI < nsub; ++sI)
                for (int qp = 0; qp < 8; ++qp) {
                    const double u = hs * (static_cast<double>(sI) + 0.5 * (gl_x[qp] + 1.0));
                    const double w = 0.5 * hs * gl_w[qp];
                    for (std::size_t i = 0; i < n_; ++i) {
                        T v(0.0);
                        for (const Term& term : f[i]) v += term.zero_rate ? term.c : term.c * aad::exp(-term.p * u);
                        fu[i] = v;
                    }
                    for (std::size_t i = 0; i < n_; ++i)
                        for (std::size_t l = 0; l <= i; ++l) cov[i * n_ + l] += w * fu[i] * fu[l];
                }
            for (std::size_t i = 0; i < n_; ++i)
                for (std::size_t l = 0; l <= i; ++l) {
                    if (drv[i] != drv[l]) cov[i * n_ + l] = rho(drv[i], drv[l]) * cov[i * n_ + l];
                    cov[l * n_ + i] = cov[i * n_ + l];
                }
            st.L = cholesky(cov, n_);
        }
    }

    std::size_t n_gaussians() const { return steps_.size() * n_; }
    std::size_t n_rates() const { return R_; }
    std::size_t n_spots() const { return M_; }
    const std::vector<double>& grid() const { return grid_; }
    const Market& market() const { return mkt_; }

    // -------------------------------------------------------------------------
    //  Um caminho: z tem n_gaussians() normais independentes.
    // -------------------------------------------------------------------------
    void generate(const double* z, ScenarioCube<T>& c, std::size_t sim) const {
        x_.assign(R_, T(0.0));
        ls_ = log_s0_;
        nu_.resize(n_);
        T Id(0.0);  // integral do x doméstico

        c.discount_ref(sim, 0) = T(1.0);
        for (std::size_t k = 0; k < R_; ++k) c.x_ref(sim, 0, k) = T(0.0);
        for (std::size_t m = 0; m < M_; ++m) c.spot_ref(sim, 0, m) = s_[m].spot;

        for (std::size_t j = 0; j < steps_.size(); ++j) {
            const Step& st = steps_[j];
            const double* zj = z + j * n_;

            // ruídos correlacionados: nu = L z
            for (std::size_t i = 0; i < n_; ++i) {
                const T* Li = &st.L[i * n_];
                T acc = Li[0] * zj[0];
                for (std::size_t l = 1; l <= i; ++l) acc += Li[l] * zj[l];
                nu_[i] = acc;
            }
            // spots: parte aleatória de int r_dom - int r_for, com x no INÍCIO do passo
            for (std::size_t m = 0; m < M_; ++m) {
                T d = st.sdrift[m] + nu_[2 * R_ + m];
                if (mode_[m] != DriftMode::Constant) d = d + st.B[0] * x_[0] + nu_[R_];
                const int fr = foreign_[m];
                if (fr >= 0) d = d - st.B[fr] * x_[fr] - nu_[R_ + fr];
                ls_[m] += d;
            }
            Id = Id + st.B[0] * x_[0] + st.muI[0] + nu_[R_];
            for (std::size_t k = 0; k < R_; ++k) x_[k] = st.e[k] * x_[k] + st.mux[k] + nu_[k];

            const std::size_t s = j + 1;
            c.discount_ref(sim, s) = aad::exp(-Id - numdet_[s]);
            for (std::size_t k = 0; k < R_; ++k) c.x_ref(sim, s, k) = x_[k];
            for (std::size_t m = 0; m < M_; ++m) c.spot_ref(sim, s, m) = aad::exp(ls_[m]);
        }
    }

    // ---- fórmulas fechadas do HW --------------------------------------------
    T log_df0(std::size_t k, double t) const {
        return t <= 0.0 ? T(0.0) : T(-(curves_[k].zero(t) * t));
    }
    T df0(std::size_t k, double t) const { return aad::exp(log_df0(k, t)); }

    // Variância de int_0^t x_k
    T V(std::size_t k, double t) const {
        if (t <= 0.0) return T(0.0);
        const T& a = r_[k].a;
        const T& s = r_[k].sigma;
        const T ea = aad::exp(-a * t);
        const T B = (1.0 - ea) / a;
        return s * s / (a * a) * (t - 2.0 * B + (1.0 - ea * ea) / (2.0 * a));
    }

    // Parte do phi_k(t) que depende de a e sigma:  phi(t) = f(0,t) + sigma^2/(2a^2) (1 - e^{-at})^2.
    // Serve para mapear o estado de um modelo de SIMULAÇÃO para o de um modelo
    // de APREÇAMENTO com outros a/sigma: a taxa curta r = x + phi é a mesma.
    T phi_convexity(std::size_t k, double t) const {
        const T& a = r_[k].a;
        const T& s = r_[k].sigma;
        const T u = 1.0 - aad::exp(-a * t);
        return s * s / (2.0 * a * a) * u * u;
    }

    // P_k(t, T) dado o estado x_k(t). Vale para qualquer curva, doméstica ou
    // estrangeira: o preço do bond é função do estado, não da medida.
    // (Recalcula V e a curva: para uso em MtM/exposição, não no laço quente.)
    T bond(std::size_t k, double t, double mat, const T& x) const {
        if (mat < t) throw std::invalid_argument("bond: vencimento antes da data");
        const T& a = r_[k].a;
        const T B = (1.0 - aad::exp(-a * (mat - t))) / a;
        return aad::exp(log_df0(k, mat) - log_df0(k, t) - B * x +
                        0.5 * (V(k, mat - t) - V(k, mat) + V(k, t)));
    }

private:
    T rho(std::size_t i, std::size_t j) const {
        if (i == j) return T(1.0);
        if (i > j) std::swap(i, j);
        return rho_[i * D_ - i * (i + 1) / 2 + (j - i - 1)];
    }

    struct RateT {
        std::vector<T> rates;
        T a, sigma, theta;
    };
    struct SpotT {
        T spot;
        std::vector<T> vols;  // 1 (constante) ou uma por faixa
        T carry, mu;
    };
    struct Step {
        std::vector<T> e, B, mux, muI;  // por curva
        std::vector<T> sdrift;          // por spot
        std::vector<T> L;               // Cholesky n x n
    };

    Market mkt_;
    std::size_t R_ = 0, M_ = 0, D_ = 0, n_ = 0;
    std::vector<RateT> r_;
    std::vector<SpotT> s_;
    std::vector<int> foreign_, spot_of_foreign_;
    std::vector<DriftMode> mode_;
    std::vector<T> rho_;

    std::vector<double> grid_;
    std::vector<ZeroCurve<T>> curves_;
    std::vector<std::vector<T>> logP_, V_;
    std::vector<T> numdet_, log_s0_;
    std::vector<Step> steps_;

    // rascunho do caminho (cada thread tem o seu gerador)
    mutable std::vector<T> x_, ls_, nu_;
};

// =============================================================================
//  Cubo: n_sims x n_steps x (1 desconto + R estados + M spots)
// =============================================================================
//
// Com T = double é o "cubo de cenários" clássico (o que o numpy faz em Python):
// memória = n_sims * n_steps * (1 + R + M) * 8 bytes.
//
// Com T = Number NUNCA se guarda o cubo inteiro: cada elemento aponta para nós
// da fita, e o cubo inteiro na fita é a estratégia ingênua de RAM. O motor
// gera o cubo em LOTES de `aad_batch` simulações, volta a fita para a marca
// entre lotes, e o tamanho do lote vira o botão de memória.
template <class T>
class ScenarioCube {
public:
    ScenarioCube(std::shared_ptr<const ScenarioGenerator<T>> model, std::size_t capacity)
        : model_(std::move(model)), cap_(capacity) {
        ns_ = model_->grid().size();
        nr_ = model_->n_rates();
        nm_ = model_->n_spots();
        disc_.resize(cap_ * ns_);
        x_.resize(cap_ * ns_ * nr_);
        s_.resize(cap_ * ns_ * nm_);
        n_ = cap_;
    }

    // Reaproveita a memória para um novo lote [first_sim, first_sim + n).
    void reset(std::size_t first_sim, std::size_t n) {
        if (n > cap_) throw std::invalid_argument("ScenarioCube: lote maior que a capacidade");
        first_ = first_sim;
        n_ = n;
    }

    std::size_t first_sim() const { return first_; }
    std::size_t n_sims() const { return n_; }
    std::size_t n_steps() const { return ns_; }
    const std::vector<double>& grid() const { return model_->grid(); }
    double time(std::size_t step) const { return model_->grid()[step]; }
    const ScenarioGenerator<T>& model() const { return *model_; }

    std::size_t step_of(double t) const {
        const auto& g = model_->grid();
        const auto it = std::lower_bound(g.begin(), g.end(), t - 1e-10);
        if (it == g.end() || std::fabs(*it - t) > 1e-10)
            throw std::invalid_argument("ScenarioCube: data fora da grade");
        return static_cast<std::size_t>(it - g.begin());
    }

    // ---- leitura (sim = índice LOCAL no lote; global = first_sim() + sim) ----
    const T& discount(std::size_t sim, std::size_t step) const { return disc_[sim * ns_ + step]; }
    T numeraire(std::size_t sim, std::size_t step) const { return 1.0 / discount(sim, step); }
    // beta(t2)/beta(t1): o fator CDI acumulado entre os passos
    T accrual(std::size_t sim, std::size_t from, std::size_t to) const {
        return discount(sim, from) / discount(sim, to);
    }
    const T& x(std::size_t sim, std::size_t step, std::size_t k) const {
        return x_[(sim * ns_ + step) * nr_ + k];
    }
    const T& spot(std::size_t sim, std::size_t step, std::size_t m) const {
        return s_[(sim * ns_ + step) * nm_ + m];
    }
    T bond(std::size_t sim, std::size_t step, std::size_t k, double maturity) const {
        return model_->bond(k, time(step), maturity, x(sim, step, k));
    }

    // ---- escrita (usada pelo gerador) ---------------------------------------
    T& discount_ref(std::size_t sim, std::size_t step) { return disc_[sim * ns_ + step]; }
    T& x_ref(std::size_t sim, std::size_t step, std::size_t k) { return x_[(sim * ns_ + step) * nr_ + k]; }
    T& spot_ref(std::size_t sim, std::size_t step, std::size_t m) { return s_[(sim * ns_ + step) * nm_ + m]; }

    std::size_t bytes() const { return (disc_.size() + x_.size() + s_.size()) * sizeof(T); }

private:
    std::shared_ptr<const ScenarioGenerator<T>> model_;
    std::size_t cap_ = 0, first_ = 0, n_ = 0, ns_ = 0, nr_ = 0, nm_ = 0;
    std::vector<T> disc_, x_, s_;
};

}  // namespace qf::xa
