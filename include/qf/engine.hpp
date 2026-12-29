#pragma once
// =============================================================================
//  Motor de Monte Carlo: preço puro, AAD e diferenças finitas
// =============================================================================
//
//  mc_price  -> T = double: só o preço, o mais rápido possível.
//  mc_aad    -> T = aad::Number: preço + TODAS as sensibilidades, numa passada.
//  mc_fd     -> bump & revalue (2 Monte Carlos por parâmetro), para conferência.
//
// ---- Como o AAD convive com o Monte Carlo sem estourar a RAM -----------------
//
// Preço = média dos payoffs:  V = (1/N) sum_i payoff_i(theta).
// A derivada da média é a média das derivadas. Então NÃO é preciso gravar os
// N caminhos numa fita só. Basta, para cada caminho:
//
//    1. voltar a fita para a MARCA (descarta o caminho anterior)
//    2. gravar o caminho i
//    3. propagar do fim até a marca
//
// Os nós ANTES da marca (os parâmetros e tudo o que o modelo pré-calculou em
// init()) recebem a soma das contribuições de todos os caminhos. No fim, uma
// única propagação marca -> início leva isso até os parâmetros.
//
//    Memória com marca:  nós(init) + nós(1 caminho)      -> constante em N
//    Memória ingênua:    nós(init) + N * nós(1 caminho)   -> cresce com N
//
// Bônus: o que está antes da marca é propagado UMA vez, não N vezes. Por isso
// vale a pena empurrar para o init() tudo que não depende do aleatório.
//
// ---- Paralelismo ---------------------------------------------------------------
// Cada thread tem a sua fita (Number::tape é thread_local), o seu modelo e a
// sua faixa de caminhos. No fim somam-se os adjuntos dos parâmetros. Memória
// total = n_threads * (init + 1 caminho).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <string>
#include <thread>
#include <vector>

#include "qf/threads.hpp"
#include "aad/gradient.hpp"
#include "aad/number.hpp"
#include "qf/rng.hpp"
#include "qf/scenario.hpp"

namespace qf {

enum class TapeStrategy {
    Mark,   // rewind para a marca a cada caminho (memória O(1) em N)
    Naive,  // grava todos os caminhos e propaga uma vez (memória O(N))
};

struct McConfig {
    std::size_t n_paths = 100000;
    std::uint64_t seed = 20261128;
    unsigned n_threads = 0;  // 0 = todos os núcleos, menos XVA_NUCLEOS_LIVRES (threads.hpp)
    TapeStrategy strategy = TapeStrategy::Mark;
};

struct McResult {
    double price = 0.0;
    double std_error = 0.0;
    std::vector<std::string> names;
    std::vector<double> sensitivities;  // d preço / d parâmetro (unidade do parâmetro)
    // Estatísticas da fita (somadas entre as threads)
    std::size_t tape_peak_nodes = 0;
    std::size_t tape_capacity_bytes = 0;
    std::size_t tape_init_nodes = 0;  // nós antes da marca (por thread)
    double seconds = 0.0;
    unsigned threads = 1;
};

namespace detail {

struct Partial {
    double sum = 0.0, sumsq = 0.0;
    std::vector<double> sens;
    aad::TapeStats stats;
};

inline unsigned resolve_threads(unsigned requested, std::size_t n_paths) {
    unsigned n = requested ? requested : default_threads();
    if (n > n_paths) n = static_cast<unsigned>(std::max<std::size_t>(1, n_paths));
    return n;
}

// Divide [0, n_paths) em faixas contíguas, uma por thread.
template <class Worker>
void run_parallel(std::size_t n_paths, unsigned nt, std::vector<Partial>& parts, Worker&& work) {
    parts.assign(nt, Partial{});
    std::vector<std::exception_ptr> errors(nt);
    std::vector<std::thread> pool;
    pool.reserve(nt);
    for (unsigned t = 0; t < nt; ++t) {
        const std::size_t b = n_paths * t / nt;
        const std::size_t e = n_paths * (t + 1) / nt;
        pool.emplace_back([&, t, b, e] {
            try {
                work(b, e, parts[t]);
            } catch (...) {
                errors[t] = std::current_exception();
            }
        });
    }
    for (auto& th : pool) th.join();
    for (auto& err : errors)
        if (err) std::rethrow_exception(err);
}

inline void finish(McResult& res, const std::vector<Partial>& parts, std::size_t n_paths) {
    double sum = 0.0, sumsq = 0.0;
    for (const auto& p : parts) {
        sum += p.sum;
        sumsq += p.sumsq;
        for (std::size_t i = 0; i < p.sens.size(); ++i) res.sensitivities[i] += p.sens[i];
        res.tape_peak_nodes += p.stats.peak_nodes;
        res.tape_capacity_bytes += p.stats.capacity_bytes;
        res.tape_init_nodes = p.stats.mark_nodes;
    }
    const double n = static_cast<double>(n_paths);
    res.price = sum / n;
    res.std_error = std::sqrt(std::max(0.0, sumsq / n - res.price * res.price) / n);
    for (auto& s : res.sensitivities) s /= n;
}

}  // namespace detail

// -----------------------------------------------------------------------------
//  Preço puro (T = double)
// -----------------------------------------------------------------------------
template <class Product, class Params>
McResult mc_price(const Product& prod, const Params& params, const McConfig& cfg) {
    using Model = typename Params::template Model<double>;
    const auto t0 = std::chrono::steady_clock::now();

    McResult res;
    res.threads = detail::resolve_threads(cfg.n_threads, cfg.n_paths);
    std::vector<detail::Partial> parts;

    detail::run_parallel(cfg.n_paths, res.threads, parts,
                         [&](std::size_t b, std::size_t e, detail::Partial& out) {
                             Model model(params);
                             model.init(prod.timeline(), prod.defline());
                             Scenario<double> path;
                             allocate_scenario(path, prod.defline());
                             std::vector<double> g(model.sim_dim());
                             const PathRng rng(cfg.seed);
                             for (std::size_t i = b; i < e; ++i) {
                                 rng.gaussians(i, g);
                                 model.generate_path(g.data(), path);
                                 const double v = prod.payoff(path);
                                 out.sum += v;
                                 out.sumsq += v * v;
                             }
                         });

    detail::finish(res, parts, cfg.n_paths);
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

// -----------------------------------------------------------------------------
//  Preço + sensibilidades por AAD (T = aad::Number)
// -----------------------------------------------------------------------------
template <class Product, class Params>
McResult mc_aad(const Product& prod, const Params& params, const McConfig& cfg) {
    using aad::Number;
    using Model = typename Params::template Model<Number>;
    const auto t0 = std::chrono::steady_clock::now();

    McResult res;
    res.names = params.names();
    res.sensitivities.assign(res.names.size(), 0.0);
    res.threads = detail::resolve_threads(cfg.n_threads, cfg.n_paths);
    std::vector<detail::Partial> parts;

    detail::run_parallel(cfg.n_paths, res.threads, parts, [&](std::size_t b, std::size_t e,
                                                              detail::Partial& out) {
        aad::Tape tape;               // fita PRÓPRIA desta thread
        aad::TapeScope scope(tape);   // Number::tape = &tape (thread_local)

        // (1) parâmetros entram na fita como folhas
        Model model(params);
        std::vector<Number*> inputs = model.parameters();
        for (Number* p : inputs) p->put_on_tape();

        // (2) init grava tudo o que não depende do aleatório: fica antes da marca
        model.init(prod.timeline(), prod.defline());

        Scenario<Number> path;
        allocate_scenario(path, prod.defline());
        std::vector<double> g(model.sim_dim());
        const PathRng rng(cfg.seed);

        // (3) MARCA
        tape.set_mark();

        Number total(0.0);  // só usado na estratégia ingênua
        for (std::size_t i = b; i < e; ++i) {
            if (cfg.strategy == TapeStrategy::Mark) tape.rewind_to_mark();  // (4) descarta o caminho anterior

            rng.gaussians(i, g);
            model.generate_path(g.data(), path);  // (5) grava o caminho
            Number pay = prod.payoff(path);

            out.sum += pay.value();
            out.sumsq += pay.value() * pay.value();

            if (cfg.strategy == TapeStrategy::Mark) {
                if (pay.active()) {
                    pay.adjoint() = 1.0;      // (6) semente
                    tape.propagate_to_mark(); // (7) volta até a marca; acumula antes dela
                }
            } else {
                total += pay;  // a fita só cresce...
            }
        }

        if (cfg.strategy == TapeStrategy::Mark) {
            tape.propagate_mark_to_start();  // (8) uma vez: marca -> parâmetros
        } else if (total.active()) {
            total.adjoint() = 1.0;
            tape.propagate_all();
        }

        out.sens.resize(inputs.size());
        for (std::size_t k = 0; k < inputs.size(); ++k) out.sens[k] = inputs[k]->adjoint();
        out.stats = tape.stats();
    });

    detail::finish(res, parts, cfg.n_paths);
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

// -----------------------------------------------------------------------------
//  Bump & revalue (diferença central), com os mesmos números aleatórios
// -----------------------------------------------------------------------------
template <class Product, class Params>
McResult mc_fd(const Product& prod, const Params& params, const McConfig& cfg,
               double rel_bump = 1e-4) {
    const auto t0 = std::chrono::steady_clock::now();
    McResult res = mc_price(prod, params, cfg);
    res.names = params.names();
    const std::vector<double> base = params.flatten();
    res.sensitivities.assign(base.size(), 0.0);
    for (std::size_t i = 0; i < base.size(); ++i) {
        const double h = rel_bump * std::max(1.0, std::fabs(base[i]));
        std::vector<double> x = base;
        Params up = params, dn = params;
        x[i] = base[i] + h;
        up.unflatten(x);
        x[i] = base[i] - h;
        dn.unflatten(x);
        res.sensitivities[i] =
            (mc_price(prod, up, cfg).price - mc_price(prod, dn, cfg).price) / (2.0 * h);
    }
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

}  // namespace qf
