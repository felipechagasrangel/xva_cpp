// Testes do explain diário (explain.hpp) e das opções do motor que ele usa: event_nodes e stable_draws.
#include <cmath>
#include <cstdio>
#include <string>

#include "qf/xasset/explain.hpp"
#include "qf/xasset/explain_sample.hpp"

using namespace qf::xa::gmc;

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "[ OK  ]" : "[FALHOU]", what.c_str());
    if (!ok) ++g_failures;
}
static std::string fmt(const char* f, double a, double b = 0.0) {
    char s[256];
    std::snprintf(s, sizeof s, f, a, b);
    return s;
}
static double dist(const Vas& a, const Vas& b) {
    double d = 0.0;
    for (std::size_t m = 0; m < a.size(); ++m) d = std::max(d, std::fabs(a[m] - b[m]));
    return d;
}
static double size(const Vas& a) { return dist(a, Vas{}); }

static SetExplain explain_one(const Snapshot& a, const Snapshot& b, std::size_t n, const GenericConfig& cfg) {
    const RatedSet &p = a.books[0].sets[n], &c = b.books[0].sets[n];
    const SetRun pr = official_run(a, p, cfg), cr = official_run(b, c, cfg);
    return explain_set(a, &p, &pr, b, &c, &cr, market_moves(a, b), cfg);
}
static const ExplainRow* row(const SetExplain& x, Effect e) {
    for (const auto& r : x.rows)
        if (r.effect == e) return &r;
    return nullptr;
}

int main() {
    const GenericConfig cfg = sample::daily_config(1000);
    sample::DailyBooks w({4}, 11);
    const Snapshot d0 = w.now();
    const auto& sets = d0.books[0].sets;

    // --- motor -----------------------------------------------------------------
    {
        std::vector<GenericNettingSet> all;
        for (const auto& s : sets) all.push_back(s.set), all.back().hazard = d0.hazard.at(s.rating);
        GenericConfig c = cfg;
        c.own = d0.own, c.col_spread_rec = d0.col_rec, c.col_spread_post = d0.col_post;
        const auto whole = GenericEngine(d0.market, all, d0.fund, c).run(SensMode::Hybrid);
        Vas sum{};
        State g = GenericEngine(d0.market, all, d0.fund, c).zero_state();
        double set_err = 0.0, big = 0.0, gerr = 0.0;
        for (std::size_t n = 0; n < sets.size(); ++n) {
            const auto r = official_run(d0, sets[n], cfg);
            add(sum, r.v);
            g = axpy(g, 1.0, r.r.dcva);
            set_err = std::max(set_err, std::fabs(r.r.cva - whole.sets[n].cva));
        }
        for (std::size_t k = 0; k < g.curve.size(); ++k)
            for (std::size_t j = 0; j < g.curve[k].size(); ++j)
                big = std::max(big, std::fabs(whole.dcva.curve[k][j])), gerr = std::max(gerr, std::fabs(whole.dcva.curve[k][j] - g.curve[k][j]));
        check(dist(sum, vas(whole)) < 1e-9 * size(sum) && set_err < 1e-9 * whole.cva,
              fmt("stable_draws: soma dos netting sets isolados = carteira inteira (dif. %.1e)", dist(sum, vas(whole)) / size(sum)));
        check(gerr < 1e-9 * big, fmt("idem para os deltas de CVA (dif. %.1e)", gerr / big));
    }
    {  // os sorteios correlacionados e as pontes: martingal dos ativos e das curvas, com nós no meio do mês
        GenericConfig c = cfg;
        c.n_paths = 40000, c.antithetic = false;
        const GenericEngine e = set_engine(d0, d0.market, sets[0].rating, sets[0].set, c);
        const std::size_t last = e.n_nodes() - 1, dom = d0.market.curve("DI");
        const int T = static_cast<int>(std::lround(e.node_time(last) * kDaysPerYear));
        std::vector<double> m1(e.n_nodes(), 0.0), m2(e.n_nodes(), 0.0);
        for (std::size_t s = 0; s < c.n_paths; ++s)
            e.observe_scenario(s, [&](const GenericEngine::MarketView& v) {
                const double x = std::exp(-v.log_b) * v.bond(dom, T);
                m1[v.node] += x, m2[v.node] += x * x;
            });
        double worst = 0.0;
        for (std::size_t i = 1; i < e.n_nodes(); ++i) {
            const double n = double(c.n_paths), a = m1[i] / n, se = std::sqrt((m2[i] / n - a * a) / n);
            worst = std::max(worst, std::fabs(a - m1[0] / n) / std::max(se, 1e-9));
        }
        check(worst < 3.5, fmt("event_nodes + ponte browniana: P(t,T)/B(t) e martingal em todos os nos (pior: %.2f e.p.)", worst));
    }
    {
        GenericConfig c = cfg;
        c.event_nodes = false;
        bool threw = false;
        try {
            set_engine(d0, d0.market, sets[0].rating, sets[0].set, c);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "sem event_nodes, data fora do mes continua sendo erro");
    }

    // --- passagem do tempo ---------------------------------------------------------
    {
        const auto f = d0.market.curves[0].f0, r = roll_curve(f, 1);
        auto lnp = [](const std::vector<double>& x, int day) {
            double s = 0.0;
            for (int k = 0; k < day; ++k) s += x[static_cast<std::size_t>(k / kDaysPerBucket)] / kDaysPerYear;
            return s;
        };
        double err = 0.0;
        for (int m = 1; m <= 60; ++m) err = std::max(err, std::fabs(lnp(r, 21 * m) - (lnp(f, 21 * m + 1) - lnp(f, 1))));
        // o balde é constante por partes: rolar mistura vizinhos, exato nas bordas dos baldes de hoje
        check(err < 1e-12, fmt("roll_curve preserva os fatores de desconto forward nas bordas (dif. %.1e)", err));
        const double V0 = official_run(d0, sets[0], cfg).engine.dump_path(0).mtm[0];
        GenericNettingSet s = sets[0].set;
        s.trades.clear();
        for (const auto& t : sets[0].set.trades)
            if (auto a = age(t, 1, d0.market, d0.market)) s.trades.push_back(*a);
        const double V1 = set_engine(d0, roll_market(d0.market, 1), sets[0].rating, s, cfg).dump_path(0).mtm[0];
        double N = 0.0;
        for (const auto& t : s.trades) N += w.info().at(t.id).notional;
        const double carry = V0 * std::expm1(d0.market.curves[0].f0[0] / kDaysPerYear);
        check(std::fabs(V1 - V0 - carry) < 2e-4 * N, fmt("um dia com forwards realizados: MtM rende o CDI (residuo de %.2f bp do notional)", 1e4 * (V1 - V0 - carry) / N));
    }

    // --- explain ----------------------------------------------------------------------
    const Snapshot d1 = w.next(false);
    std::size_t runs = 0;
    double close = 0.0, other = 0.0, slip = 0.0, moved = 0.0, left = 0.0;
    for (std::size_t n = 0; n < d1.books[0].sets.size(); ++n) {
        const auto x = explain_one(d0, d1, n, cfg);
        Vas sum = x.previous;
        for (const auto& r : x.rows) add(sum, r.actual);
        close = std::max(close, dist(sum, x.current));
        other = std::max(other, size(row(x, Effect::Other)->actual) / size(x.current));
        runs += x.runs;
        if (sets[n].set.csa) continue;  // com MTA há saltos: o slippage não é só convexidade
        for (const auto& r : x.rows)
            if (r.effect == Effect::Delta || r.effect == Effect::Vol) {
                moved += std::fabs(total(r.actual));
                slip += total(r.actual) - total(r.predicted);
                left += total(r.actual) - total(r.predicted) - total(r.convexity);
            }
    }
    check(close < 1e-6, fmt("explain fecha: D-1 + efeitos = D (dif. %.1e)", close));
    check(other < 1e-9, fmt("dia sem evento: 'other' = 0 (%.1e do XVA)", other));
    check(std::fabs(slip) < 0.05 * moved && std::fabs(left) < 0.5 * std::fabs(slip),
          fmt("slippage de mercado = %.2f%% do efeito; com convexidade sobra %.3f%%", 100 * slip / moved, 100 * left / moved));
    check(runs < 12 * d1.books[0].sets.size(), fmt("%.1f simulacoes extras por netting set", double(runs) / double(d1.books[0].sets.size())));

    {  // slippage de segunda ordem: metade do choque, um quarto do slippage; sobra de terceira ordem
        std::size_t n = 0;
        while (sets[n].set.csa) ++n;
        double s[2], r[2];
        for (int k = 0; k < 2; ++k) {
            Snapshot z = d0;
            z.day = d0.day + 1;
            z.market = roll_market(d0.market, 1);
            for (double& f : z.market.curves[0].f0) f += (k ? 0.5 : 1.0) * 50e-4;
            for (auto& t : z.books[0].sets[n].set.trades) t = *age(t, 1, z.market, d0.market);
            const auto x = explain_one(d0, z, n, cfg);
            const ExplainRow& q = *row(x, Effect::Delta);
            s[k] = total(q.actual) - total(q.predicted);
            r[k] = s[k] - total(q.convexity);
        }
        check(s[0] / s[1] > 3.0 && s[0] / s[1] < 5.0 && std::fabs(r[0]) < 0.2 * std::fabs(s[0]),
              fmt("choque de 50 bp: slippage quadratico (razao %.2f); convexidade explica %.0f%%", s[0] / s[1], 100 * (1 - r[0] / s[0])));
    }
    {  // cada evento cai no seu efeito
        Snapshot z = d1;
        auto& s = z.books[0].sets;
        s[0].rating = s[0].rating == "BB" ? "BBB" : "BB";
        auto x = explain_one(d0, z, 0, cfg);
        check(row(x, Effect::Rating) && size(row(x, Effect::Rating)->actual) > 0.0 && size(row(x, Effect::Other)->actual) < 1e-9 * size(x.current),
              "mudanca de rating cai em 'rating', e nada sobra");
        s[1].set.trades.erase(s[1].set.trades.begin());
        x = explain_one(d0, z, 1, cfg);
        check(row(x, Effect::Exits) && !row(x, Effect::Entries) && size(row(x, Effect::Other)->actual) < 1e-9 * size(x.current),
              "trade encerrado cai em 'exits'");
        s[2].set.trades.push_back(fixed_vs_cdi("NOVO", "DI", 0.14, 2.0, 2e7, true));
        x = explain_one(d0, z, 2, cfg);
        check(row(x, Effect::Entries) && !row(x, Effect::Exits) && size(row(x, Effect::Other)->actual) < 1e-9 * size(x.current),
              "trade novo cai em 'entries'");
        qf::xa::Csa c;
        c.threshold_cpty = c.threshold_own = 1e5;
        s[3].set.csa = c;
        x = explain_one(d0, z, 3, cfg);
        check(size(row(x, Effect::Other)->actual) > 0.0 && x.events.back().type == "csa", "CSA novo cai em 'other', com o evento registrado");
    }
    {  // netting set novo e netting set que saiu
        const RatedSet& q = d1.books[0].sets[0];
        const SetRun r = official_run(d1, q, cfg);
        const auto in = explain_set(d0, nullptr, nullptr, d1, &q, &r, {}, cfg);
        const SetRun r0 = official_run(d0, sets[0], cfg);
        const auto out = explain_set(d0, &sets[0], &r0, d1, nullptr, nullptr, market_moves(d0, d1), cfg);
        Vas sum = out.previous;
        for (const auto& k : out.rows) add(sum, k.actual);
        check(dist(in.rows[0].actual, r.v) == 0.0 && size(sum) < 1e-6 && row(out, Effect::Exits), "netting set novo e netting set encerrado fecham");
        check(dist(in.files.explain_pos(), r.v) + size(in.files.cross()) == 0.0 && dist(out.files.explain_pos(), row(out, Effect::Exits)->actual) < 1e-9 && size(out.files.standard) == 0.0, "nos arquivos, os dois ficam em explain_pos");
    }
    {  // arquivos do dia: cada um igual a uma rodada cheia montada à mão
        double gap = 0.0, step = 0.0, cross = 0.0;
        for (std::size_t n = 0; n < sets.size(); ++n) {
            Snapshot z = d1;
            RatedSet& c = z.books[0].sets[n];
            c.rating = c.rating == "BB" ? "BBB" : "BB";
            c.set.lgd = 0.5;
            c.set.trades.push_back(fixed_vs_cdi("NOVO", "DI", 0.14, 2.0, 2e7, true));
            for (double& h : z.own.hazard.values) h *= 1.1;
            const auto x = explain_one(d0, z, n, cfg);
            const DayFiles& f = x.files;
            const int days = z.day - d0.day;
            auto aged = [&](const GenericMarket& to, const OfficialFixings* official = nullptr) {  // a carteira de D-1, na data de D
                RatedSet s = sets[n];
                s.set.trades.clear();
                for (const auto& k : sets[n].set.trades)
                    if (auto a = age(k, days, to, d0.market, official, z.day)) s.set.trades.push_back(std::move(*a));
                return s;
            };
            Snapshot t = d0;
            t.market = roll_market(d0.market, days);
            Snapshot m = t, p = t;
            m.market = z.market, m.fund = z.fund, m.col_rec = z.col_rec, m.col_post = z.col_post;
            p.hazard = z.hazard, p.own = z.own;
            RatedSet q = aged(t.market), old = c;
            q.rating = c.rating, q.set.lgd = c.set.lgd;
            old.set.trades.pop_back();
            const Vas a = official_run(d0, sets[n], cfg).v, b = official_run(z, c, cfg).v;
            gap = std::max({gap, dist(f.standard_prev, a), dist(f.standard, b), dist(f.theta, official_run(t, aged(t.market), cfg).v), dist(f.market, official_run(m, aged(z.market, &z.fixings), cfg).v), dist(f.pd, official_run(p, q, cfg).v),
                            dist(f.pos, official_run(z, old, cfg).v)});
            step = std::max(step, dist(f.explain_pos(), row(x, Effect::Entries)->actual));
            Vas back = f.explain_theta();
            add(back, f.explain_market()), add(back, f.explain_pd()), add(back, f.explain_pos()), add(back, f.cross());
            cross = std::max(cross, dist(back, x.current - x.previous));
        }
        check(gap < 1e-6 && step < 1e-6 && cross < 1e-6, fmt("standard, theta, market, pd e pos = rodadas cheias montadas a mao (dif. %.0e)", gap));
    }
    for (int days : {1, 3, 25}) {  // dia sem surpresa: os forwards de ontem se realizam, e spots, credito, funding e posicao param
        double rest = 0.0, theta = 0.0, gap = 0.0, hedge = 0.0;
        for (std::size_t n = 0; n < sets.size(); ++n) {
            Snapshot z = d0;
            z.day += days, z.market = roll_market(d0.market, days);
            auto& s = z.books[0].sets[n].set;
            s.trades.clear();
            for (const auto& k : sets[n].set.trades)
                if (auto a = age(k, days, z.market, d0.market)) s.trades.push_back(std::move(*a));
            const SetExplain x = explain_one(d0, z, n, cfg);
            const DayFiles& f = x.files;
            rest = std::max({rest, size(f.explain_market()), size(f.explain_pd()), size(f.explain_pos()), size(f.cross())});
            hedge = std::max({hedge, size(f.hedge_dv01), size(f.hedge_spot), size(f.hedge_vega), size(f.hedge_funding)});
            theta = std::max(theta, size(f.explain_theta())), gap = std::max(gap, dist(f.delta(), f.explain_theta()));
        }
        check(theta > 1.0 && rest < 1e-6 && gap < 1e-6 && hedge == 0.0, fmt("%.0f dia(s) sem surpresa: o delta inteiro e theta; market, pd, pos, cross e hedges sao zero (%.0e)", days, rest));
    }
    {  // a curva parada por prazo, no mesmo dia sem surpresa, acusaria um movimento: e o que a curva rolada evita
        const auto &f = d0.market.curves[0].f0, r = roll_curve(f, 1);
        double fake = 0.0;
        for (std::size_t j = 0; j + 1 < f.size(); ++j) fake = std::max(fake, std::fabs(r[j] - f[j]));
        double off = 0.0;  // -ln do desconto (em dias) ate o mesmo vencimento: pela curva de ontem, menos o dia que passou, e pela rolada
        for (int m = 1; m <= 23; ++m) {
            double a = -f[0], b = 0.0;
            for (int j = 0; j < m; ++j) a += 21.0 * f[j], b += 21.0 * r[j];
            off = std::max(off, std::fabs(a + f[m] - b));
        }
        check(fake > 1e-5 && off < 1e-12, fmt("curva rolada: o desconto ate cada vencimento nao muda (%.0e), embora a taxa no mesmo prazo ande ate %.1f bp", off, 1e4 * fake));
    }
    {  // um grupo por vez, na mesma data: os outros termos e o cross sao zero
        std::size_t n = 0;
        while (sets[n].set.csa) ++n;
        Snapshot z = d0;
        for (auto& [r, h] : z.hazard)
            for (double& v : h.values) v *= 1.2;
        DayFiles f = explain_one(d0, z, n, cfg).files;
        check(size(f.explain_pd()) > 0.0 && size(f.explain_market()) + size(f.explain_pos()) + size(f.cross()) < 1e-6, "so o credito muda: tudo em explain_pd, cross zero");
        z = d0, z.books[0].sets[n].set.trades.push_back(fixed_vs_cdi("NOVO", "DI", 0.14, 2.0, 2e7, true));
        f = explain_one(d0, z, n, cfg).files;
        check(size(f.explain_pos()) > 0.0 && size(f.explain_market()) + size(f.explain_pd()) + size(f.cross()) < 1e-6, "so a posicao muda: tudo em explain_pos, cross zero");
        double s[2];
        for (int k = 0; k < 2; ++k) {
            z = d0;
            for (double& v : z.market.curves[0].f0) v += (k ? 0.5 : 1.0) * 50e-4;
            const SetExplain x = explain_one(d0, z, n, cfg);
            f = x.files, s[k] = total(f.slippage());
            if (!k) check(size(f.explain_market()) > 0.0 && size(f.explain_pd()) + size(f.explain_pos()) + size(f.cross()) < 1e-6 && dist(f.hedge_dv01, row(x, Effect::Delta)->predicted) < 1e-6 && size(f.hedge_spot) + size(f.hedge_vega) == 0.0,
                          "so o juro muda: tudo em explain_market, e o hedge e so DV01");
        }
        check(s[0] / s[1] > 3.0 && s[0] / s[1] < 5.0, fmt("slippage = explain_market - hedges e quadratico (razao %.2f)", s[0] / s[1]));
        double before = 0.0, after = 0.0;
        for (const auto& q : sets) {
            if (q.set.csa) continue;
            z = d0;
            for (auto& a : z.market.scalars) a.S0 *= 1.01;
            f = explain_one(d0, z, static_cast<std::size_t>(&q - sets.data()), cfg).files;
            before += std::fabs(total(f.explain_market())), after += std::fabs(total(f.slippage()));
        }
        check(before > 0.0 && after < 0.1 * before, fmt("so o cambio e os ativos mudam: o hedge deles tira %.0f%% do slippage", 100 * (1 - after / before)));
        z = d0;
        for (double& v : z.market.curves[0].f0) v += 50e-4;
        for (auto& [r, h] : z.hazard)
            for (double& v : h.values) v *= 1.2;
        f = explain_one(d0, z, n, cfg).files;
        check(size(f.cross()) > 0.0 && size(f.cross()) < 0.5 * size(f.explain_market()), "juro e credito juntos: sobra o cross");
    }
    std::printf(g_failures ? "\n%d FALHA(S)\n" : "\nTUDO OK (%d falhas)\n", g_failures);
    return g_failures != 0;
}
