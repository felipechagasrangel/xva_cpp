#pragma once
// =============================================================================
//  Motor do gerador multifator: cubo em lotes, preço, AAD e bump
// =============================================================================
//
//  simulate(...)  -> ScenarioCube<double> com as simulações pedidas. É a saída
//                    "crua" do Monte Carlo: discount(sim, step), spot(...), ...
//  xmc_price      -> preço (double), cubo em lotes de cfg.batch simulações.
//  xmc_aad        -> preço + todas as sensibilidades.
//  xmc_fd         -> bump & revalue, para conferência.
//
// ---- AAD com cubo: o lote é o botão da RAM ----------------------------------
//
//   fita = [ parâmetros | init do gerador (curvas, drifts, Choleskys) ] MARCA [ lote ]
//
//   para cada lote de B simulações:
//       voltar a fita para a marca
//       gerar o cubo do lote          (B caminhos na fita)
//       total = soma dos payoffs do lote
//       semente em total, propagar até a marca
//   propagar marca -> início (uma vez)
//
//   memória da fita ~ init + B * nós_por_caminho
//
// B = 1 é o mínimo de memória. B maior não muda o resultado (é a mesma soma),
// só gasta mais RAM. O ponto é que o código do produto continua vendo um cubo
// (sim, step), igual ao da versão double, sem saber que a fita é reciclada.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <vector>

#include "aad/gradient.hpp"
#include "qf/engine.hpp"  // McResult, detail::run_parallel / finish
#include "qf/rng.hpp"
#include "qf/xasset/scenarios.hpp"

namespace qf::xa {

struct XConfig {
    std::size_t n_paths = 100000;
    std::uint64_t seed = 20261128;
    unsigned n_threads = 0;      // 0 = todos os núcleos
    std::size_t batch = 512;     // simulações por lote do cubo (preço em double)
    std::size_t aad_batch = 1;   // simulações por lote NA FITA (memória do AAD)
    double max_dt = 0.25;        // passo máximo da grade (anos)
};

// Grade: {0} + datas do produto, refinada para passos <= max_dt. As datas do
// produto ficam exatas na grade (step_of as encontra).
inline std::vector<double> make_xgrid(std::vector<double> dates, double max_dt) {
    dates.push_back(0.0);
    std::sort(dates.begin(), dates.end());
    std::vector<double> base;
    for (double t : dates) {
        if (t < 0.0) throw std::invalid_argument("make_xgrid: data negativa");
        if (base.empty() || t - base.back() > 1e-10) base.push_back(t);
    }
    std::vector<double> g{0.0};
    for (std::size_t i = 1; i < base.size(); ++i) {
        const double a = base[i - 1], b = base[i];
        const std::size_t n =
            max_dt > 0.0 ? std::max<std::size_t>(1, static_cast<std::size_t>(std::ceil((b - a) / max_dt - 1e-9)))
                         : 1;
        for (std::size_t k = 1; k < n; ++k) g.push_back(a + (b - a) * static_cast<double>(k) / static_cast<double>(n));
        g.push_back(b);
    }
    return g;
}

// Datas do produto + trocas de faixa de vol do mercado.
inline std::vector<double> product_grid(const std::vector<double>& dates, const Market& mkt, double max_dt) {
    std::vector<double> d = dates;
    for (double k : mkt.vol_knots()) d.push_back(k);
    return make_xgrid(d, max_dt);
}

// Grade do usuário + trocas de faixa de vol (sem refinar). step_of(t) acha cada data.
inline std::vector<double> with_vol_knots(const std::vector<double>& grid, const Market& mkt) {
    std::vector<double> d = grid;
    for (double k : mkt.vol_knots()) d.push_back(k);
    return make_xgrid(d, 0.0);
}

template <class T>
void fill_batch(const ScenarioGenerator<T>& gen, ScenarioCube<T>& cube, const PathRng& rng,
                std::vector<double>& g, std::size_t first, std::size_t n) {
    cube.reset(first, n);
    for (std::size_t s = 0; s < n; ++s) {
        rng.gaussians(first + s, g);  // semente por simulação GLOBAL
        gen.generate(g.data(), cube, s);
    }
}

// Saída crua: o cubo das simulações [first_sim, first_sim + n_sims).
inline ScenarioCube<double> simulate(const Market& mkt, const std::vector<double>& grid,
                                     std::size_t first_sim, std::size_t n_sims, std::uint64_t seed) {
    auto gen = std::make_shared<ScenarioGenerator<double>>(mkt);
    gen->init(with_vol_knots(grid, mkt));
    ScenarioCube<double> cube(gen, n_sims);
    std::vector<double> g(gen->n_gaussians());
    fill_batch(*gen, cube, PathRng(seed), g, first_sim, n_sims);
    return cube;
}

// -----------------------------------------------------------------------------
template <class Product>
McResult xmc_price(const Product& prod, const Market& mkt, const XConfig& cfg) {
    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<double> grid = product_grid(prod.dates(), mkt, cfg.max_dt);
    McResult res;
    res.threads = detail::resolve_threads(cfg.n_threads, cfg.n_paths);
    std::vector<detail::Partial> parts;

    detail::run_parallel(cfg.n_paths, res.threads, parts,
                         [&](std::size_t b, std::size_t e, detail::Partial& out) {
                             auto gen = std::make_shared<ScenarioGenerator<double>>(mkt);
                             gen->init(grid);
                             const std::size_t B = std::max<std::size_t>(1, cfg.batch);
                             ScenarioCube<double> cube(gen, B);
                             std::vector<double> g(gen->n_gaussians());
                             const PathRng rng(cfg.seed);
                             for (std::size_t s0 = b; s0 < e; s0 += B) {
                                 const std::size_t n = std::min(B, e - s0);
                                 fill_batch(*gen, cube, rng, g, s0, n);
                                 for (std::size_t s = 0; s < n; ++s) {
                                     const double v = prod.payoff(cube, s);
                                     out.sum += v;
                                     out.sumsq += v * v;
                                 }
                             }
                         });

    detail::finish(res, parts, cfg.n_paths);
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

// -----------------------------------------------------------------------------
template <class Product>
McResult xmc_aad(const Product& prod, const Market& mkt, const XConfig& cfg) {
    using aad::Number;
    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<double> grid = product_grid(prod.dates(), mkt, cfg.max_dt);
    McResult res;
    res.names = mkt.names();
    res.sensitivities.assign(res.names.size(), 0.0);
    res.threads = detail::resolve_threads(cfg.n_threads, cfg.n_paths);
    std::vector<detail::Partial> parts;

    detail::run_parallel(cfg.n_paths, res.threads, parts, [&](std::size_t b, std::size_t e,
                                                              detail::Partial& out) {
        aad::Tape tape;
        aad::TapeScope scope(tape);

        // (1) entradas: curvas, a/sigma, spots, vols, correlações
        auto gen = std::make_shared<ScenarioGenerator<Number>>(mkt);
        std::vector<Number*> inputs = gen->parameters();
        for (Number* p : inputs) p->put_on_tape();

        // (2) init: curvas, drifts quanto, covariâncias e Choleskys de cada passo
        gen->init(grid);
        tape.set_mark();  // (3)

        const std::size_t B = std::max<std::size_t>(1, cfg.aad_batch);
        ScenarioCube<Number> cube(gen, B);
        std::vector<double> g(gen->n_gaussians());
        const PathRng rng(cfg.seed);

        for (std::size_t s0 = b; s0 < e; s0 += B) {
            const std::size_t n = std::min(B, e - s0);
            tape.rewind_to_mark();                // (4) descarta o lote anterior
            fill_batch(*gen, cube, rng, g, s0, n);  // (5) grava B caminhos
            Number total(0.0);
            for (std::size_t s = 0; s < n; ++s) {
                const Number v = prod.payoff(cube, s);
                out.sum += v.value();
                out.sumsq += v.value() * v.value();
                total += v;
            }
            if (total.active()) {
                total.adjoint() = 1.0;     // (6)
                tape.propagate_to_mark();  // (7)
            }
        }
        tape.propagate_mark_to_start();  // (8)

        out.sens.resize(inputs.size());
        for (std::size_t k = 0; k < inputs.size(); ++k) out.sens[k] = inputs[k]->adjoint();
        out.stats = tape.stats();
    });

    detail::finish(res, parts, cfg.n_paths);
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

// -----------------------------------------------------------------------------
template <class Product>
McResult xmc_fd(const Product& prod, const Market& mkt, const XConfig& cfg, double rel_bump = 1e-4) {
    const auto t0 = std::chrono::steady_clock::now();
    McResult res = xmc_price(prod, mkt, cfg);
    res.names = mkt.names();
    const std::vector<double> base = mkt.flatten();
    res.sensitivities.assign(base.size(), 0.0);
    for (std::size_t i = 0; i < base.size(); ++i) {
        const double h = rel_bump * std::max(1.0, std::fabs(base[i]));
        std::vector<double> x = base;
        Market up = mkt, dn = mkt;
        x[i] = base[i] + h;
        up.unflatten(x);
        x[i] = base[i] - h;
        dn.unflatten(x);
        res.sensitivities[i] = (xmc_price(prod, up, cfg).price - xmc_price(prod, dn, cfg).price) / (2.0 * h);
    }
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

}  // namespace qf::xa
