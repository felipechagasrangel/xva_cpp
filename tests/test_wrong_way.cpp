// Perda no default do cliente e wrong-way risk do dólar (wrong_way.hpp): conta à mão, sentido, e cada salto contra a rodada inteira.
#include <cstdio>
#include <string>

#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/swap.hpp"
#include "qf/xasset/views.hpp"

using namespace qf::xa::gmc;

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "[ OK  ]" : "[FALHOU]", what.c_str());
    if (!ok) ++g_failures;
}
static std::string fmt(const char* f, double a, double b = 0.0, double c = 0.0) {
    char s[300];
    std::snprintf(s, sizeof s, f, a, b, c);
    return s;
}
static double gap(double a, double b) { return std::fabs(a - b) / (1.0 + std::fabs(b)); }

static void run() {
    sample::DailyBooks world({5}, 11);
    for (int d = 0; d < 3; ++d) world.next();
    Snapshot s = world.now();
    s.pfe.reset();
    const GenericConfig cfg = sample::daily_config(1000);
    const auto& fx = s.market.scalars[s.market.scalar("USDBRL")];
    const double T = 2.0, K = fx.S0 * 1.05, lgd = 0.55;
    auto discount = [&](const std::string& curve) {  // 24 meses de 21 dias
        const auto& f = s.market.curves[s.market.curve(curve)].f0;
        double a = 0.0;
        for (int j = 0; j < 24; ++j) a += f[static_cast<std::size_t>(j)] / 12.0;
        return std::exp(-a);
    };
    const double usd = discount(fx.drift.foreign), brl = discount("DI");
    auto value = [&](double Q, double J) { return Q * (fx.S0 * (1.0 + J) * usd - K * brl); };
    auto one = [&](double Q, double J = 0.0) {
        RatedSet n;
        n.rating = "BBB", n.set.id = "N", n.set.lgd = lgd, n.set.fx_jump = {"USDBRL", J};
        n.set.trades = {forward_on("F", "DI", "USDBRL", K, T, T, Q)};
        return n;
    };
    auto ladder = [&](const RatedSet& n) { return jump_ladder(s, n, official_run(s, n, cfg).r, cfg); };
    {  // um NDF só, sem CSA
        const JumpLadder buy = ladder(one(4e6)), sell = ladder(one(-4e6));
        double hand = 0.0;
        bool up = true, down = true;
        for (std::size_t k = 0; k < 6; ++k) {
            const double J = kJumpSizes[k];
            hand = std::max({hand, gap(buy.rows[k].loss, lgd * std::max(value(4e6, J), 0.0)), gap(sell.rows[k].loss, lgd * std::max(value(-4e6, J), 0.0))});
            if (k) up = up && buy.rows[k].cva > buy.rows[k - 1].cva, down = down && sell.rows[k].cva < sell.rows[k - 1].cva;
        }
        check(hand < 1e-9 && buy.rows[5].loss > 1e5 && sell.rows[0].loss > 1e5, fmt("sem CSA: perda de hoje = LGD x max(V com o dolar saltado, 0), nos seis saltos (%.0e)", hand));
        check(up, fmt("compra de dolar e wrong-way: CVA de %.0f, %.0f sem salto, a %.0f com +30%%", buy.rows[0].cva, buy.rows[2].cva, buy.rows[5].cva));
        check(down, fmt("venda de dolar e right-way: CVA de %.0f, %.0f sem salto, a %.0f com +30%%", sell.rows[0].cva, sell.rows[2].cva, sell.rows[5].cva));
        check(buy.runs == 5 && buy.rows[2].official && buy.rows[2].cva == official_run(s, one(4e6), cfg).r.cva, "sem salto oficial: a linha de salto zero e a propria rodada, sem simular de novo");
    }
    {  // com CSA: o colateral é o de antes do salto
        double hand = 0.0;
        for (const double Q : {4e6, -4e6})
            for (const bool given : {false, true}) {
                RatedSet n = one(Q);
                n.set.csa = qf::xa::Csa{};
                n.set.csa->threshold_cpty = 2e5, n.set.csa->threshold_own = 3e5;
                if (given) n.set.balance = 1.5e5;
                const double held = given ? 1.5e5 : n.set.csa->required(value(Q, 0.0));
                for (const JumpRow& r : ladder(n).rows) hand = std::max(hand, gap(r.loss, lgd * std::max(value(Q, r.size) - held, 0.0)));
            }
        check(hand < 1e-9, fmt("com CSA: perda = LGD x max(V saltado - colateral de hoje, 0), com saldo informado ou o que o CSA exige (%.0e)", hand));
    }
    {  // salto oficial fora da lista
        const RatedSet n = one(4e6, 0.15);
        const JumpLadder o = ladder(n);
        bool order = o.rows.size() == 7 && o.runs == 6;
        for (std::size_t k = 1; k < o.rows.size(); ++k) order = order && o.rows[k].size > o.rows[k - 1].size;
        check(order && o.rows[4].official && o.rows[4].size == 0.15 && o.rows[4].cva == official_run(s, n, cfg).r.cva && o.rows[3].cva < o.rows[4].cva && o.rows[4].cva < o.rows[5].cva,
              fmt("salto oficial de 15%%: entra na ordem, e cobra %.0f a mais de CVA que sem salto", o.rows[4].cva - o.rows[2].cva));
    }
    double full = 0.0, same = 0.0, stress = 0.0;
    int dollars = 0, others = 0;
    for (const auto& n : s.books[0].sets) {  // carteira inteira: cada salto contra a rodada feita do zero
        const SetRun base = official_run(s, n, cfg);
        const JumpLadder o = jump_ladder(s, n, base.r, cfg);
        const bool moves = in_dollar(n.set);
        ++(moves ? dollars : others);
        for (const auto& r : o.rows) {
            RatedSet q = n;
            q.set.fx_jump = {"USDBRL", r.size};
            const SetRun z = official_run(s, q, cfg);
            full = std::max({full, gap(r.cva, z.r.cva), gap(r.loss, default_loss(z.r, n.set.lgd))});
            if (!moves) same = std::max(same, gap(r.cva, base.r.cva));
        }
        if (!moves && o.runs) same = 1.0;
        for (const auto& x : stress_set(s, n, base, cfg))
            if (x.scenario.find("no default do cliente") != std::string::npos) stress = std::max(stress, gap(x.v[0], o.rows[4].cva));
    }
    check(dollars && others && full < 1e-9, fmt("%.0f netting sets com dolar e %.0f sem: cada salto = rodada completa do zero (%.0e)", dollars, others, full));
    check(same == 0.0, "sem dolar: nenhuma simulacao a mais, e CVA e perda iguais em todos os saltos");
    check(stress < 1e-9, "+20% da escada = cenario de estresse do dolar no default");
    {  // cotação: o estresse à parte e o junto dão a mesma escada, e só os trades novos mudam o antes para o depois
        const RatedSet& set = s.books[0].sets[0];
        const QuoteTrade t{forward_on("NOVO", "DI", "USDBRL", K, T, T, 2e6), "NDF", 2e6 * fx.S0, T};
        const auto shocks = standard_shocks(s, set.rating);
        const Stress apart = price_stress(s, set, {t}, cfg, shocks);
        const Quote q = price_quote(s, set, {t}, cfg, shocks), bare = price_quote(s, set, {t}, cfg, {});
        double d = 0.0;
        for (std::size_t k = 0; k < 6; ++k) d = std::max({d, gap(apart.after.rows[k].cva, q.jumps_after.rows[k].cva), gap(apart.before.rows[k].loss, q.jumps_before.rows[k].loss)});
        check(d < 1e-9 && gap(q.jumps_after.rows[2].cva - q.jumps_before.rows[2].cva, q.incremental()[0]) < 1e-9 && bare.jumps_after.rows.empty(), fmt("cotacao: a escada sai com o estresse, e sem salto da o CVA incremental (%.0e)", d));
    }
}

int main() {
    try {
        run();
    } catch (const std::exception& e) {
        check(false, e.what());
    }
    std::printf(g_failures ? "\n%d FALHA(S)\n" : "\nTUDO OK (%d falhas)\n", g_failures);
    return g_failures != 0;
}
