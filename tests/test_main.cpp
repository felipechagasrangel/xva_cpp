// Testes sem framework. Cada CHECK imprime OK/FALHOU, e o processo retorna 1
// se algum falhar (é isso que o ctest lê).
//
// O que é testado:
//   1. núcleo do AAD: gradiente de funções conhecidas x diferenças finitas;
//   2. gerador: inversa da normal;
//   3. cada produto: MC dentro de 4 desvios padrão da fórmula fechada;
//   4. AAD do MC = bump do MC com os mesmos números aleatórios (prova que a
//      fita está certa, sem depender de erro estatístico);
//   5. estratégia MARCA = estratégia INGÊNUA;
//   6. resultado independente do número de threads.

#include <cmath>
#include <cstdio>
#include <string>
#include <type_traits>
#include <vector>

#include "aad/gradient.hpp"
#include "qf/analytic.hpp"
#include "qf/engine.hpp"
#include "qf/models/gbm.hpp"
#include "qf/models/hull_white.hpp"

static int g_failures = 0;

static void check(bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? " OK  " : "FALHOU", what.c_str());
    if (!ok) ++g_failures;
}

static bool close_rel(double a, double b, double rel, double abs_floor) {
    return std::fabs(a - b) <= rel * std::fabs(b) + abs_floor;
}

static std::string fmt(const char* f, double a, double b) {
    char buf[256];
    std::snprintf(buf, sizeof(buf), f, a, b);
    return buf;
}

static void check_vectors(const std::vector<double>& a, const std::vector<double>& b, double rel,
                          double abs_floor, const std::string& what) {
    bool ok = a.size() == b.size();
    double worst = 0.0;
    for (std::size_t i = 0; ok && i < a.size(); ++i) {
        if (!close_rel(a[i], b[i], rel, abs_floor)) ok = false;
        worst = std::max(worst, std::fabs(a[i] - b[i]));
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), " (max |dif| = %.3e)", worst);
    check(ok, what + buf);
}

// ---------------------------------------------------------------------------
static void test_aad_core() {
    std::printf("\nNucleo do AAD\n");
    auto f = [](const auto& x) {
        return x[0] * x[1] + aad::exp(x[0]) / x[1] + aad::sqrt(x[0]) - aad::log(x[1]) +
               aad::normal_cdf(x[0] - x[1]) + aad::pow(x[1], 1.5) - 3.0 * x[0];
    };
    const std::vector<double> x = {0.7, 1.3};
    std::vector<double> g;
    const double y = aad::gradient(f, x, g);
    const std::vector<double> gfd = aad::fd_gradient(f, x);
    check(std::fabs(y - f(x)) < 1e-14, "valor gravado = valor em double");
    check_vectors(g, gfd, 1e-7, 1e-9, "gradiente AAD = diferencas finitas");

    // Constantes não gravam nós
    aad::Tape tape;
    aad::TapeScope scope(tape);
    aad::Number c1(2.0), c2(3.0);
    aad::Number c3 = c1 * c2 + aad::exp(c1);
    check(tape.size() == 0 && !c3.active(), "operacoes so com constantes nao gravam nos");
    aad::Number v(1.5);
    v.put_on_tape();
    aad::Number w = 2.0 * v + 1.0;  // 2 nós unários
    check(tape.size() == 3 && w.active(), "2.0*v + 1.0 grava 1 folha + 2 nos unarios");
}

static void test_rng() {
    std::printf("\nGerador\n");
    // Até z = 4. Acima disso N(z) = 1 - eps, e o double guarda eps com poucos
    // dígitos: o erro vem da representação de p, não do algoritmo.
    double worst = 0.0;
    for (double z = -6.0; z <= 4.0; z += 0.25)
        worst = std::max(worst, std::fabs(qf::inverse_normal(aad::normal_cdf(z)) - z));
    char buf[96];
    std::snprintf(buf, sizeof(buf), "inverse_normal(N(z)) = z em [-6, 4]  (erro %.2e)", worst);
    check(worst < 1e-9, buf);
}

// ---------------------------------------------------------------------------
static qf::HullWhiteParams hw_params() {
    qf::HullWhiteParams hw;
    hw.pillars = {0.5, 1, 2, 3, 5, 7, 10, 15};
    hw.zeros = {0.040, 0.041, 0.042, 0.043, 0.044, 0.045, 0.046, 0.047};
    hw.a = 0.03;
    hw.sigma = 0.01;
    return hw;
}

// kinked = payoff com quina (max(x, 0)). Nesse caso o bump com CRN tem um ruído
// próprio: os caminhos que cruzam o strike dentro de +-h. Esse ruído cai só
// como sqrt(h), então a comparação com o AAD precisa de tolerância maior. O
// AAD é a derivada pathwise exata; quem erra aqui é o bump.
template <class Product, class Params, class Analytic>
static void test_product(const char* name, const Product& prod, const Params& params,
                         Analytic&& analytic, std::size_t n_paths, bool kinked) {
    std::printf("\n%s\n", name);
    qf::McConfig cfg;
    cfg.n_paths = n_paths;

    const qf::McResult aad = qf::mc_aad(prod, params, cfg);
    const qf::McResult pr = qf::mc_price(prod, params, cfg);
    const qf::McResult fd = qf::mc_fd(prod, params, cfg, 1e-5);

    if constexpr (!std::is_same_v<std::decay_t<Analytic>, std::nullptr_t>) {
        const double pv = analytic(params.flatten());
        check(std::fabs(aad.price - pv) < 4.0 * aad.std_error,
              fmt("MC dentro de 4 desvios da formula (MC %.4f, fechada %.4f)", aad.price, pv));
    }
    check(std::fabs(aad.price - pr.price) < 1e-9 * (1.0 + std::fabs(pr.price)),
          "preco AAD = preco double");
    // AAD pathwise vs FD com CRN: limite h -> 0 do mesmo estimador.
    double scale = 0.0;
    for (double s : aad.sensitivities) scale = std::max(scale, std::fabs(s));
    const double rel = kinked ? 2e-3 : 1e-5;
    const double floor = (kinked ? 1e-4 : 1e-7) * scale;
    check_vectors(aad.sensitivities, fd.sensitivities, rel, floor,
                  kinked ? "AAD(MC) ~ bump(MC), mesmos aleatorios (payoff com quina)"
                         : "AAD(MC) = bump(MC), mesmos aleatorios (payoff suave)");
}

static void test_products() {
    const qf::HullWhiteParams hw = hw_params();
    const std::size_t nz = hw.zeros.size();

    const qf::Swap swap(0.0, 10.0, 0.5, 0.045, 1e6, true);
    test_product("Swap (Hull-White)", swap, hw,
                 [&](const std::vector<double>& x) {
                     qf::ZeroCurve<double> c(hw.pillars, std::vector<double>(x.begin(), x.begin() + nz));
                     return qf::swap_pv_analytic(c, swap);
                 },
                 50'000, /*kinked=*/false);

    const qf::Cap cap(1.0, 10.0, 0.25, 0.045, 1e6);
    test_product("Cap (Hull-White)", cap, hw,
                 [&](const std::vector<double>& x) {
                     qf::ZeroCurve<double> c(hw.pillars, std::vector<double>(x.begin(), x.begin() + nz));
                     return qf::cap_pv_analytic(c, x[nz], x[nz + 1], cap);
                 },
                 50'000, /*kinked=*/true);

    qf::GbmParams gbm{100.0, 0.05, 0.02, 0.2};
    const qf::EuropeanOption call(1.0, 100.0, true);
    test_product("Call europeia (GBM)", call, gbm,
                 [&](const std::vector<double>& x) {
                     return qf::black_scholes(x[0], x[1], x[2], x[3], 100.0, 1.0, true);
                 },
                 200'000, /*kinked=*/true);

    const qf::EuropeanOption put(2.0, 90.0, false);
    test_product("Put europeia (GBM)", put, gbm,
                 [&](const std::vector<double>& x) {
                     return qf::black_scholes(x[0], x[1], x[2], x[3], 90.0, 2.0, false);
                 },
                 200'000, /*kinked=*/true);

    const qf::AsianOption asian(1.0, 12, 100.0, true);
    test_product("Asiatica (GBM)", asian, gbm, nullptr, 100'000, /*kinked=*/true);

    qf::GbmParams fx{5.40, 0.11, 0.045, 0.15};
    const qf::Ndf ndf(1.0, 1.0 + 2.0 / 252.0, 5.80, 1e6, true);
    test_product("NDF (GBM)", ndf, fx,
                 [&](const std::vector<double>& x) { return qf::ndf_pv_analytic(x[0], x[1], x[2], ndf); },
                 100'000, /*kinked=*/false);
}

// ---------------------------------------------------------------------------
static void test_engine_invariants() {
    std::printf("\nMotor de Monte Carlo\n");
    const qf::HullWhiteParams hw = hw_params();
    const qf::Cap cap(1.0, 5.0, 0.25, 0.045, 1e6);

    qf::McConfig cfg;
    cfg.n_paths = 5'000;
    cfg.n_threads = 1;
    cfg.strategy = qf::TapeStrategy::Naive;
    const qf::McResult naive = qf::mc_aad(cap, hw, cfg);
    cfg.strategy = qf::TapeStrategy::Mark;
    const qf::McResult mark = qf::mc_aad(cap, hw, cfg);
    check_vectors(mark.sensitivities, naive.sensitivities, 1e-10, 1e-12, "estrategia MARCA = INGENUA");
    check(mark.tape_capacity_bytes * 20 < naive.tape_capacity_bytes,
          fmt("marca usa >20x menos memoria (%.1f MB x %.1f MB)",
              mark.tape_capacity_bytes / 1048576.0, naive.tape_capacity_bytes / 1048576.0));

    cfg.n_threads = 7;
    const qf::McResult mt = qf::mc_aad(cap, hw, cfg);
    check(std::fabs(mt.price - mark.price) < 1e-9 * std::fabs(mark.price),
          "preco igual com 1 e 7 threads");
    check_vectors(mt.sensitivities, mark.sensitivities, 1e-10, 1e-12, "sensibilidades iguais com 1 e 7 threads");
}

int main() {
    test_aad_core();
    test_rng();
    test_products();
    test_engine_invariants();
    std::printf("\n%s (%d falha(s))\n", g_failures ? "FALHOU" : "TUDO OK", g_failures);
    return g_failures ? 1 : 0;
}
