// Swaps longos por pernas (swap.hpp), com curvas reais da B3: preço contra a conta em Python (tools/casos_swaps.py),
// deltas e vegas contra fita e bump, envelhecimento e martingal.
#include <cmath>
#include <cstdio>
#include <future>
#include <string>
#include <vector>

#include "qf/xasset/quote.hpp"
#include "qf/xasset/swap.hpp"

using namespace qf::xa::gmc;

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "[ OK  ]" : "[FALHOU]", what.c_str());
    if (!ok) ++g_failures;
}
static std::string fmt(const char* f, double a, double b = 0.0, double c = 0.0) {
    char s[256];
    std::snprintf(s, sizeof s, f, a, b, c);
    return s;
}
static GenericConfig config(std::size_t paths) {
    GenericConfig c;
    c.n_paths = paths;
    c.stable_draws = c.event_nodes = true;
    c.own.hazard = flat_curve(0.01);
    return c;
}
static GenericNettingSet one(GenericTrade t) {
    GenericNettingSet n;
    n.id = "N";
    n.trades = {std::move(t)};
    return n;
}
static double v0(const GenericMarket& m, const GenericTrade& t) { return GenericEngine(m, {one(t)}, {}, config(2)).dump_path(0).mtm[0]; }

static int run(const std::string& data) {
    const GenericMarket m = read_market(data + "/mercado_2026-12-23.txt").market;
    const auto cases = read_swaps(data + "/casos_swaps.txt");
    GenericMarket still = m;  // sem vol: sem convexidade, como na conta em Python
    for (auto& c : still.curves)
        for (auto& row : c.vol) std::fill(row.begin(), row.end(), 0.0);
    for (auto& x : still.scalars) x.vol = 0.0;

    double worst = 0.0;
    std::size_t flows = 0;
    for (const auto& w : cases) {
        const double N = std::fabs(w.legs[0].notional) * (w.legs[0].kind == LegKind::Usd || w.legs[0].kind == LegKind::Sofr ? m.scalars[0].S0 : 1.0);
        const double V = v0(still, w.trade()), ref = w.extra.at("mtm"), bp = (V - ref) / N * 1e4;
        for (const auto& l : w.legs) flows += l.pay.size();
        worst = std::max(worst, std::fabs(bp));
        std::printf("       %s  %5.1f anos  motor %+14.2f  exato %+14.2f  dif. %+6.2f bp do notional  convexidade %+6.2f bp\n", w.id.c_str(),
                    w.maturity(), V, ref, bp, (v0(m, w.trade()) - V) / N * 1e4);
    }
    check(cases.size() == 15 && worst < 3.0, fmt("%.0f swaps, %.0f fluxos: motor x curva exata, no maximo %.2f bp do notional", double(cases.size()), double(flows), worst));

    {  // taxa ao par
        double gap = 0.0;
        for (const auto& w : cases) {
            SwapText q = w;
            q.par = 0;
            const double r = par_level(m, [&](double x) { return q.trade(x); }, 0.05, config(2));
            gap = std::max(gap, std::fabs(v0(m, q.trade(r)) / w.legs[0].notional));
        }
        check(gap < 1e-9, fmt("taxa ao par zera o MtM dos 15 (%.0e do notional)", gap));
    }
    {  // cada trade com a sua contraparte, em paralelo
        std::vector<std::future<std::array<double, 3>>> job;
        for (const auto& w : cases)
            job.push_back(std::async(std::launch::async, [&m, w] {
                GenericConfig c = config(16);
                c.vega = true;
                c.n_threads = 1;
                const GenericEngine e(m, {one(w.trade())}, {}, c);
                const GenericResult h = e.run(SensMode::Hybrid), t = e.run(SensMode::FullTape);
                double d = 0.0, v = 0.0, b = 0.0;
                auto cmp = [](const std::vector<double>& x, const std::vector<double>& y, double& out) {
                    double big = 1.0;  // R$ por 100%: abaixo disso é só arredondamento
                    for (double q : y) big = std::max(big, std::fabs(q));
                    for (std::size_t j = 0; j < y.size(); ++j) out = std::max(out, std::fabs(x[j] - y[j]) / big);
                };
                for (auto [hs, ts] : {std::pair{&h.dcva, &t.dcva}, {&h.dfva, &t.dfva}}) {
                    for (std::size_t k = 0; k < hs->curve.size(); ++k) cmp(hs->curve[k], ts->curve[k], d);
                    cmp(hs->scalar, ts->scalar, d);
                }
                for (std::size_t k = 0; k < h.vcva.curve.size(); ++k)
                    for (std::size_t f = 0; f < h.vcva.curve[k].size(); ++f) cmp(h.vcva.curve[k][f], t.vcva.curve[k][f], v);
                State dir = e.zero_state();
                for (std::size_t k = 0; k < m.curves.size(); ++k)
                    for (double& y : dir.curve[k]) y = m.curves[k].derived() ? 0.0 : 1.0 + 0.3 * double(k);
                const BumpResult r = bump(e, dir, 1e-7);
                b = std::fabs(dot(h.dcva, dir) - r.dcva) / std::max(1.0, std::fabs(r.dcva));
                return std::array{d, v, b};
            }));
        double d = 0.0, v = 0.0, b = 0.0;
        for (auto& j : job) {
            const auto [x, y, z] = j.get();
            d = std::max(d, x), v = std::max(v, y), b = std::max(b, z);
        }
        check(d < 1e-8 && v < 1e-8 && b < 1e-4, fmt("CVA e FVA dos 15: delta hibrido = fita (%.0e), vega (%.0e), = bump (%.0e)", d, v, b));
    }
    {  // martingal: os fluxos e o que sobra, descontados, valem V(0) em qualquer data
        double z = 0.0, rel = 0.0;
        for (std::size_t k : {3u, 9u, 12u, 14u}) {  // a S15 tem a convexidade do início futuro
            GenericTrade t = cases[k].trade();
            // antes do primeiro pagamento não há fluxo: E[D V] = V(0)
            double first = 99.0;
            for (const auto& l : cases[k].legs)
                for (double p : l.pay)
                    if (p > 0.0) { first = std::min(first, p); break; }
            const GenericEngine e(m, {one(t)}, {}, config(4000));
            const double V = e.dump_path(0).mtm[0];
            const auto dates = e.dump_path(0).t;  // só as datas de exposição
            std::size_t i = 0, node = 0;
            while (i + 1 < dates.size() && dates[i + 1] < first - 1e-9) ++i;
            while (std::fabs(e.node_time(node) - dates[i]) > 1e-9) ++node;
            if (i == 0) throw std::runtime_error("sem data antes do primeiro pagamento");
            double a = 0.0, s = 0.0;
            for (std::size_t p = 0; p < 4000; p += 2) {
                double x = 0.0;
                for (std::size_t q : {p, p + 1}) {
                    double B = 0.0;
                    e.observe_scenario(q, [&](const GenericEngine::MarketView& mv) { if (mv.node == node) B = mv.log_b; });
                    x += 0.5 * e.dump_path(q).mtm[i] * std::exp(-B);
                }
                a += x / 2000.0, s += x * x / 2000.0;
            }
            const double se = std::sqrt((s - a * a) / 2000.0);
            z = std::max(z, std::fabs(a - V) / se), rel = std::max(rel, se / std::fabs(cases[k].legs[0].notional));
        }
        check(z < 3.5, fmt("media do MtM descontado = V(0) (ate %.1f erros padrao; erro padrao ate %.2f%% do notional)", z, 100 * rel));
    }
    {  // o dia seguinte, sem choque de mercado: o valor muda pouco e nada quebra ao cruzar um pagamento
        double jump = 0.0;
        int alive = 0;
        for (const auto& w : cases) {
            std::optional<GenericTrade> t = w.trade();
            GenericMarket mk = m;
            for (int d = 0; d < 140 && t; d += 20) {
                const GenericMarket next = roll_market(mk, 20);
                t = age(*t, 20, next, mk);
                mk = next;
                if (t) jump = std::max(jump, std::fabs(v0(mk, *t) / w.legs[0].notional));
            }
            alive += t.has_value();
        }
        check(alive == 15 && jump < 3.0 && std::isfinite(jump), "140 dias a frente: todos vivos, com pagamentos e fixings no caminho");
    }
    {  // saldo que amortiza: 1 bp ao ano vale menos que no bullet
        GenericConfig c = config(64);
        Snapshot s;
        s.market = m;
        s.hazard = {{"A", flat_curve(0.02)}, {"B", flat_curve(0.04)}};
        s.own.hazard = flat_curve(0.01), s.fund.borrow = flat_curve(0.01), s.fund.lend = flat_curve(0.005);
        s.col_rec = s.col_post = flat_curve(0.0);
        RatedSet n;
        n.set.id = "N", n.rating = "A";
        const double N = 100.0, T = 2.0;
        QuoteTrade flat{cases[0].trade(), "x", N, T, {}}, half{cases[0].trade(), "x", N, T, {{0, 100.0}, {252, 50.0}, {504, 0.0}}};
        const double a = price_quote(s, n, {flat}, c, {}).bp_value, b = price_quote(s, n, {half}, c, {}).bp_value;
        check(b > 0.70 * a && b < 0.80 * a, fmt("bp ao ano pelo saldo devedor: %.3f do bullet", b / a));
    }
    {
        auto refuses = [&](SwapLeg l, const char* word) {
            GenericTrade t;
            t.id = "X";
            try {
                add_leg(t, l);
            } catch (const std::invalid_argument& e) {
                return std::string(e.what()).find(word) != std::string::npos;
            }
            return false;
        };
        const SwapLeg good{LegKind::Usd, 100.0, 0.05, 1.0, "1D", 0.0, {0.5, 1.0}, {50.0, 50.0}, {0.5, 0.5}};
        SwapLeg sum = good, order = good, gone = good, no_alpha = good;
        sum.amort = {50.0, 40.0}, order.pay = {0.5, 0.5}, gone.pay = {-1.0, -0.5}, no_alpha.alpha.clear();
        check(refuses(sum, "nao soma") && refuses(order, "nao crescentes") && refuses(gone, "vencida") && refuses(no_alpha, "incompleto"),
              "cronograma que nao fecha e recusado");
    }
    std::printf(g_failures ? "\n%d FALHA(S)\n" : "\nTUDO OK (%d falhas)\n", g_failures);
    return g_failures != 0;
}

int main(int argc, char** argv) {
    try {
        return run(argc > 1 ? argv[1] : "data");
    } catch (const std::exception& e) {
        std::printf("[FALHOU] excecao: %s\n", e.what());
        return 1;
    }
}
