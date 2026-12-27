#pragma once
// =============================================================================
//  Perfil de exposição: simular com um modelo, apreçar com outro
// =============================================================================
//
// Exposição em t = valor do trade em t, num cenário. São dois modelos:
//
//   SIMULAÇÃO (o cubo)   como o mundo evolui até t:
//                          PFE -> medida real, vols históricas
//                          XVA -> neutra ao risco, vols implícitas
//   APREÇAMENTO (Pricer) quanto o trade vale em t dado o estado:
//                          sempre neutra ao risco (o MtM que a mesa marcaria)
//
// O estado é a taxa curta r(t) e os spots. Se os dois modelos têm a e sigma
// diferentes, o x de um não é o x do outro, mas a taxa curta é a mesma:
//   r = x_sim + phi_sim(t) = x_prc + phi_prc(t)
//   x_prc = x_sim + [conv_sim(t) - conv_prc(t)],   conv = sigma^2/(2a^2) (1-e^{-at})^2
// (o f(0,t) das duas phi é o da mesma curva inicial e se cancela).
//
// Medidas (por data t da grade, só t < vencimento):
//   EE(t)   = E[max(V,0)]                 exposição esperada (não descontada)
//   PFE(t)  = quantil q de max(V,0)       exposição potencial futura
//   ENE(t)  = E[min(V,0)]
//   EPE*(t) = E[D(t) max(V,0)]            descontada (só faz sentido na neutra)
//   CVA     = LGD * sum EPE*(t_i) * [S(t_{i-1}) - S(t_i)],  S(t) = e^{-lambda t}

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <vector>

#include "qf/xasset/engine.hpp"
#include "qf/xasset/scenarios.hpp"

namespace qf::xa {

class Pricer {
public:
    explicit Pricer(const Market& pricing) : prc_(std::make_shared<ScenarioGenerator<double>>(pricing)) {
        if (pricing.real_world())
            throw std::invalid_argument("Pricer: o modelo de apreçamento precisa ser neutro ao risco");
        prc_->init({0.0, 1.0});  // bond() não usa a grade; init monta as curvas
    }

    const Market& market() const { return prc_->market(); }

    // P_k(t, T) no cenário (sim, step) de um cubo gerado por OUTRO modelo.
    double bond(const ScenarioCube<double>& c, std::size_t sim, std::size_t step, std::size_t k, double T) const {
        const double t = c.time(step);
        const double x_prc = c.x(sim, step, k) + c.model().phi_convexity(k, t) - prc_->phi_convexity(k, t);
        return prc_->bond(k, t, T, x_prc);
    }

private:
    std::shared_ptr<ScenarioGenerator<double>> prc_;
};

struct ExposureProfile {
    double quantile = 0.975;
    std::vector<double> t, ee, pfe, ene, epe_disc;
    std::vector<double> mean_v_disc;  // E[D(t) V(t)]: na neutra ao risco deve ser V(0)
};

template <class Swap>
ExposureProfile exposure_profile(const Swap& sw, const Market& sim, const Market& pricing, std::size_t n_sims,
                                 std::uint64_t seed, double max_dt = 0.25, double q = 0.975) {
    const auto grid = product_grid(sw.dates(), sim, max_dt);
    const ScenarioCube<double> c = simulate(sim, grid, 0, n_sims, seed);
    const Pricer p(pricing);

    ExposureProfile e;
    e.quantile = q;
    std::vector<double> pos(n_sims);
    for (std::size_t j = 0; j < c.n_steps(); ++j) {
        const double t = c.time(j);
        if (t >= sw.maturity) break;
        if (t < sw.start) continue;
        double ee = 0.0, ene = 0.0, epe = 0.0, mv = 0.0;
        for (std::size_t s = 0; s < n_sims; ++s) {
            const double v = sw.mtm(c, s, j, p);
            pos[s] = std::max(v, 0.0);
            ee += pos[s];
            ene += std::min(v, 0.0);
            epe += c.discount(s, j) * pos[s];
            mv += c.discount(s, j) * v;
        }
        const std::size_t k = std::min(n_sims - 1, static_cast<std::size_t>(q * static_cast<double>(n_sims)));
        std::nth_element(pos.begin(), pos.begin() + static_cast<std::ptrdiff_t>(k), pos.end());
        const double nd = static_cast<double>(n_sims);
        e.t.push_back(t);
        e.ee.push_back(ee / nd);
        e.ene.push_back(ene / nd);
        e.pfe.push_back(pos[k]);
        e.epe_disc.push_back(epe / nd);
        e.mean_v_disc.push_back(mv / nd);
    }
    return e;
}

// CVA unilateral com hazard rate constante. A integral no tempo é aproximada
// pela soma nos pontos da grade (EPE no início de cada intervalo).
inline double cva(const ExposureProfile& e, double lgd, double hazard, double maturity) {
    double v = 0.0;
    for (std::size_t i = 0; i < e.t.size(); ++i) {
        const double t0 = e.t[i];
        const double t1 = i + 1 < e.t.size() ? e.t[i + 1] : maturity;
        v += e.epe_disc[i] * (std::exp(-hazard * t0) - std::exp(-hazard * t1));
    }
    return lgd * v;
}

}  // namespace qf::xa
