// CSA bilateral e unilateral no motor: regra da chamada, conta fechada, simetrias, limites e deltas.
#include <cstdio>
#include <map>
#include <set>
#include <functional>

#include "qf/xasset/audit.hpp"
#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/quote.hpp"

using namespace qf::xa::gmc;
using qf::xa::Csa;
using qf::xa::kNeverPosts;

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
enum Who { Both, Client, Own };
static Csa csa(Who w, double th = 0.0, double mta = 0.0, int mpor = 10) {
    Csa c;
    c.threshold_cpty = w == Own ? kNeverPosts : th, c.threshold_own = w == Client ? kNeverPosts : th;
    c.mta_cpty = c.mta_own = mta, c.mpor_days = mpor;
    return c;
}
static double gap(const std::vector<double>& a, const std::vector<double>& b) {
    double g = a.size() == b.size() ? 0.0 : 1e300;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) g = std::max(g, std::fabs(a[i] - b[i]));
    return g;
}
static double top(const std::vector<double>& v) { return *std::max_element(v.begin(), v.end()); }
static bool below(const std::vector<double>& a, const std::vector<double>& b, double tol) {  // a <= b em toda data
    bool ok = a.size() == b.size();
    for (std::size_t i = 0; ok && i < a.size(); ++i) ok = a[i] <= b[i] + tol;
    return ok;
}
static std::vector<GenericTrade> trades(double k = 1.0) {  // k = -1: a carteira do outro lado da mesa
    auto t = std::vector<GenericTrade>{forward_on("ndf", "DI", "USDBRL", 6.2, 2.0, 2.0, k * 4e6), fixed_vs_cdi("pre", "DI", 0.145, 3.0, 3e7, k > 0.0),
                                       foreign_vs_cdi("usd", "DI", "USDBRL", 0.05, 2.5, 2e6, 1.08e7, k < 0.0)};
    return t;
}

int main() try {
    {  // a chamada, na mao: threshold 100, MTA 50
        struct Step { double held, v, want; };
        const Csa c = csa(Client, 100, 50), o = csa(Own, 100, 50), b = csa(Both, 100, 50);
        bool ok = true;
        for (const Step& s : {Step{0, 120, 0}, {0, 160, 60}, {60, 130, 60}, {60, 105, 5}, {60, 100, 0}, {60, -500, 0}, {5, -500, 5}, {0, -500, 0}, {0, 150, 50}})
            ok = ok && c.call(s.held, s.v) == s.want && o.call(-s.held, -s.v) == -s.want;
        check(ok, "chamada na mao: unilateral so chama de um lado, e o MTA vale tambem na devolucao");
        check(b.call(60, -500) == -400 && b.call(0, 160) == c.call(0, 160) && b.call(0, -160) == o.call(0, -160), "chamada na mao: o bilateral passa de receber a entregar numa chamada so");
        check(c.client_posts() && !c.we_post() && !o.client_posts() && o.we_post() && b.client_posts() && b.we_post(), "quem entrega, pelos termos");
    }

    const sample::DailyBooks w({3}, 11);
    Snapshot s = w.now();
    s.pfe.reset();
    GenericConfig cfg = sample::daily_config(400);
    auto set = [&](std::optional<Csa> c, double k = 1.0) {
        RatedSet n;
        n.set.id = "N", n.rating = "BBB", n.set.trades = trades(k), n.set.csa = std::move(c);
        return n;
    };
    auto run = [&](std::optional<Csa> c, double k = 1.0) { return official_run(s, set(std::move(c), k), cfg); };
    const SetRun none = run(std::nullopt), both = run(csa(Both)), client = run(csa(Client)), own = run(csa(Own));
    const auto &N = none.r.sets[0], &B = both.r.sets[0], &C = client.r.sets[0], &O = own.r.sets[0];
    const double tol = 1e-9 * top(N.epe);

    {  // cenario a cenario
        const AuditRun b = audit_run(s, set(csa(Both)), cfg), c = audit_run(s, set(csa(Client)), cfg), o = audit_run(s, set(csa(Own)), cfg);
        double split = 0.0, wrong = 0.0;
        std::size_t live = 0;
        for (std::size_t p = 0; p < cfg.n_paths; ++p)
            for (std::size_t e = 0; e < b.balance[0][p].size(); ++e) {
                const double x = b.balance[0][p][e], y = c.balance[0][p][e], z = o.balance[0][p][e];
                split = std::max({split, std::fabs(y - std::max(x, 0.0)), std::fabs(z - std::min(x, 0.0))});
                wrong = std::max({wrong, -y, z});
                live += x != 0.0;
            }
        check(split < 1e-6 && wrong <= 0.0 && live > 1000, fmt("MTA zero: o saldo unilateral e a parte positiva (ou negativa) do bilateral, em %.0f saldos", double(live)));
    }
    check(top(C.col_post) == 0.0 && top(O.col_rec) == 0.0 && top(C.col_rec) > 0.0 && gap(C.col_rec, B.col_rec) < tol && gap(O.col_post, B.col_post) < tol, "so o cliente entrega: nada entregamos; so nos: nada recebemos");
    check(below(C.epe, B.epe, tol) && below(B.epe, O.epe, tol) && below(C.epe, N.epe, tol) && below(N.epe, O.epe, tol), "EPE em toda data: so o cliente <= bilateral e sem CSA <= so nos");
    check(below(O.ene, B.ene, tol) && below(B.ene, C.ene, tol) && below(O.ene, N.ene, tol) && below(N.ene, C.ene, tol), "ENE em toda data: a ordem contraria");
    check(below(C.pfe, B.pfe, 1.0) && below(C.pfe, N.pfe, 1.0) && below(N.pfe, O.pfe, 1.0), "PFE na mesma ordem da EPE");
    check(client.v[3] * own.v[3] < 0.0 && std::fabs(client.v[3] + own.v[3] - both.v[3]) < 1e-6 * std::fabs(both.v[3]) + 1e-6, fmt("ColVA: sinais opostos (%.1f e %.1f), e a soma e o bilateral (%.1f)", client.v[3], own.v[3], both.v[3]));

    {  // o outro lado da mesa: V troca de sinal, e o CSA troca de dono
        bool ok = true;
        for (double th : {0.0, 5e5})
            for (double mta : {0.0, 3e5}) {
                const auto a = run(csa(Client, th, mta)).r.sets[0], b = run(csa(Own, th, mta), -1.0).r.sets[0];
                ok = ok && gap(a.epe, b.ene) < tol && gap(a.ene, b.epe) < tol && gap(a.col_rec, b.col_post) < tol;
            }
        check(ok, "espelho: carteira ao contrario e CSA ao contrario trocam EPE com ENE, com e sem threshold e MTA");
    }
    {  // sem atraso, o unilateral E metade perfeito, metade sem CSA. A diferenca vem so do MPOR
        const auto c = run(csa(Client, 0, 0, 0)).r.sets[0], o = run(csa(Own, 0, 0, 0)).r.sets[0], b = run(csa(Both, 0, 0, 0)).r.sets[0];
        check(top(c.epe) < tol && gap(c.ene, N.ene) < tol && top(o.ene) < tol && gap(o.epe, N.epe) < tol && top(b.epe) < tol && top(b.ene) < tol, "MPOR zero: um lado zera e o outro e o sem CSA, exatos");
        double prev = 0.0, extra = 0.0;
        bool up = true;
        for (int m : {1, 5, 10, 20}) {
            const SetRun r = run(csa(Client, 0, 0, m));
            up = up && r.v[0] > prev && r.v[1] - none.v[1] > extra, prev = r.v[0], extra = r.v[1] - none.v[1];
        }
        check(up, fmt("MPOR de 1 a 20 dias: crescem o CVA (ate %.0f) e o excesso do DVA sobre o sem CSA (ate %.0f)", prev, extra));
    }
    {
        double prev = client.v[0], dva = client.v[1];
        bool up = true;
        for (double th : {2e5, 1e6, 5e6}) {
            const SetRun r = run(csa(Client, th));
            up = up && r.v[0] >= prev && r.v[1] <= dva && r.v[1] >= none.v[1] - 1e-6, prev = r.v[0], dva = r.v[1];
        }
        check(up && prev <= none.v[0] + 1e-6, "threshold maior: o CVA sobe ate o sem CSA, e o DVA desce ate ele");
        Csa far = csa(Client);
        far.threshold_own = 1e13;
        Csa never = csa(Client);
        never.threshold_cpty = kNeverPosts;
        const Va4 a = run(never).v;
        double d = 0.0;
        for (int m = 0; m < 4; ++m) d = std::max(d, std::fabs(a[m] - none.v[m]));
        check(run(far).v == client.v, "o valor que marca quem nao entrega nao entra na conta");
        check(d < 1e-9 * std::fabs(none.v[0]), fmt("ninguem entrega = sem CSA (diferenca de R$ %.0e)", d));
    }
    {  // cada direcao usa o MTA de quem move o dinheiro
        Csa keep = csa(Client), shut = csa(Client);
        keep.mta_own = 1e11, shut.mta_cpty = 1e11;  // nunca devolvemos; o cliente nunca chega a entregar
        const AuditRun k = audit_run(s, set(keep), cfg);
        bool rises = true;
        std::size_t grew = 0;
        for (const auto& path : k.balance[0])
            for (std::size_t e = 1; e < path.size() && k.r.t[e] < 1.9; ++e) rises = rises && path[e] >= path[e - 1], grew += path[e] > path[e - 1];
        // sem saldo informado, o motor supoe que o colateral de hoje ja cobre o MtM de hoje
        RatedSet zero = set(shut);
        zero.set.balance = 0.0;
        const Va4 z = official_run(s, zero, cfg).v, y = run(shut).v;
        check(std::fabs(z[0] - none.v[0]) < 1e-6 && std::fabs(z[1] - none.v[1]) < 1e-6 && y[0] < 0.9 * none.v[0], "saldo de hoje: zero e sem novas chamadas = sem CSA; sem informar, ja comeca coberto");
        check(rises && grew > 100, "MTA: a entrega usa o do cliente e a devolucao usa o nosso, mesmo no unilateral");
    }
    {  // reuso
        Csa c = csa(Client), o = csa(Own);
        c.rehypothecation = o.rehypothecation = false;
        const SetRun rc = run(c), ro = run(o);
        check(std::fabs(rc.v[2] - none.v[2]) < 1e-9 * std::fabs(none.v[2]) + 1e-6 && rc.v[0] == client.v[0] && ro.v == own.v && client.v[2] < none.v[2] && none.v[2] < own.v[2],
              fmt("FVA: receber sem reuso = sem CSA; com reuso cai (%.0f < %.0f); entregar sobe (%.0f), e o reuso nao importa", client.v[2], none.v[2], own.v[2]));
    }
    for (Who who : {Client, Own}) {  // deltas
        for (double mta : {0.0, 3e5}) {
            GenericConfig q = cfg;
            q.pfe = false, q.n_paths = 200;
            const RatedSet n = set(csa(who, 0, mta));
            const GenericEngine e = set_engine(s, s.market, n.rating, n.set, q);
            const GenericResult h = e.run(SensMode::Hybrid), f = e.run(SensMode::FullTape);
            const std::size_t x = s.market.scalar("USDBRL");
            double tape = 0.0, bump = 0.0;
            const State *hs[] = {&h.dcva, &h.ddva, &h.dfva, &h.dcolva}, *fs[] = {&f.dcva, &f.ddva, &f.dfva, &f.dcolva};
            for (int m = 0; m < 4; ++m) {
                double big = std::fabs(fs[m]->scalar[x]);
                for (const auto& c : fs[m]->curve) for (double v : c) big = std::max(big, std::fabs(v));
                tape = std::max(tape, std::fabs(hs[m]->scalar[x] - fs[m]->scalar[x]) / big);
                for (std::size_t c = 0; c < hs[m]->curve.size(); ++c) tape = std::max(tape, gap(hs[m]->curve[c], fs[m]->curve[c]) / big);
            }
            if (mta == 0.0) {  // com MTA o bump salta: a conferencia dele esta em test_generic_mc
                auto at = [&](double k) { Snapshot z = s; z.market.scalars[x].S0 *= 1.0 + k; return va4(set_engine(z, z.market, n.rating, n.set, q).run()); };
                const Va4 d = at(1e-5) - at(-1e-5);
                for (int m = 0; m < 4; ++m) bump = std::max(bump, std::fabs(d[m] / (2e-5 * s.market.scalars[x].S0) / hs[m]->scalar[x] - 1.0));
            }
            check(tape < 1e-9 && bump < 2e-3, std::string(who == Client ? "so o cliente" : "so nos") + (mta > 0.0 ? ", com MTA" : ", sem MTA") + fmt(": delta hibrido = fita (%.0e)", tape) + (mta > 0.0 ? "" : fmt(" = bump (%.0e)", bump)));
        }
    }
    {  // conta fechada: juros sem vol, um NDF, MPOR zero. Com o cliente entregando acima de H, a EPE e uma trava de calls: E[min(V+, H)]
        Snapshot z = s;
        for (auto& c : z.market.curves) for (auto& row : c.vol) for (double& v : row) v = 0.0;
        const double Q = 4e6, K = 6.2, T = 2.0, H = 1.5e6;
        const auto& fx = z.market.scalars[z.market.scalar("USDBRL")];
        auto disc = [&](const char* name, double t) { double y = 0.0; const auto& f = z.market.curves[z.market.curve(name)].f0; for (int j = 0; j < int(std::lround(12 * t)); ++j) y += f[j] / 12.0; return std::exp(-y); };
        const double PT = disc("DI", T), F = fx.S0 * disc("USD", T) / PT;
        auto call = [&](double k, double t) { const double sd = fx.vol * std::sqrt(t), d = std::log(F / k) / sd + 0.5 * sd; return PT * Q * (F * aad::normal_cdf(d) - k * aad::normal_cdf(d - sd)); };
        auto put = [&](double k, double t) { return call(k, t) - PT * Q * (F - k); };
        GenericConfig q = cfg;
        q.n_paths = 40000, q.pfe = false;
        double worst = 0.0;
        for (Who who : {Client, Own}) {
            RatedSet n = set(csa(who, H, 0, 0));
            n.set.trades = {forward_on("ndf", "DI", "USDBRL", K, T, T, Q)};
            const auto r = set_engine(z, z.market, n.rating, n.set, q).run();
            for (std::size_t e = 1; e + 1 < r.t.size(); ++e) {
                const double t = r.t[e], m = 12.0 * t;
                if (t < 0.25 || t > 1.9 || std::fabs(m - std::round(m)) > 1e-9) continue;
                const double h = H * disc("DI", t) / (Q * PT);  // o threshold, em cambio a termo
                const double epe = call(K, t) - (who == Client ? call(K + h, t) : 0.0), ene = put(K, t) - (who == Own ? put(K - h, t) : 0.0);
                worst = std::max({worst, std::fabs(r.sets[0].epe[e] / epe - 1.0), std::fabs(r.sets[0].ene[e] / ene - 1.0)});
            }
        }
        check(worst > 0.0 && worst < 0.03, fmt("NDF com threshold = trava de opcoes de Black, nas duas direcoes (maior desvio %.2f%%, 40 mil cenarios)", 100 * worst));
    }
    {  // carteira: dois NDFs opostos se anulam, e nao ha o que chamar
        RatedSet n = set(csa(Client));
        n.set.trades = {forward_on("a", "DI", "USDBRL", 6.2, 2.0, 2.0, 4e6), forward_on("b", "DI", "USDBRL", 6.2, 2.0, 2.0, -4e6)};
        const SetRun r = official_run(s, n, cfg);
        check(std::max({std::fabs(r.v[0]), std::fabs(r.v[1]), std::fabs(r.v[2]), std::fabs(r.v[3])}) < 1e-3, "operacoes opostas: todos os VAs zero, com CSA unilateral");
        RatedSet old = set(csa(Client));
        old.set.trades.resize(1);
        const QuoteTrade add{trades()[1], "Pre x CDI", 3e7, 3.0};
        RatedSet all = old;
        all.set.trades.push_back(add.trade);
        const Quote q = price_quote(s, old, {add}, cfg, standard_shocks(s, "BBB"));
        const Va4 a = official_run(s, all, cfg).v, b = official_run(s, old, cfg).v;
        bool ok = q.after == a && q.before == b;
        for (const auto& k : q.scenarios) for (double v : k.incremental) ok = ok && std::isfinite(v);
        check(ok, "cotacao em netting set unilateral: antes e depois = rodadas oficiais, e todos os cenarios saem");
    }
    {  // renegociar de bilateral para unilateral entre dois dias
        sample::DailyBooks d({1}, 5);
        Snapshot a = d.now();
        a.books[0].sets[0].set.csa = csa(Both, 1e5);
        Snapshot b = a;
        b.day += 1, b.books[0].sets[0].set.csa = csa(Client, 1e5);
        const auto &p = a.books[0].sets[0], &c = b.books[0].sets[0];
        const SetRun ra = official_run(a, p, cfg), rb = official_run(b, c, cfg);
        const SetExplain x = explain_set(a, &p, &ra, b, &c, &rb, market_moves(a, b), cfg);
        Va4 sum = x.previous;
        for (const auto& r : x.rows) add(sum, r.actual);
        double left = 0.0;
        for (int m = 0; m < 4; ++m) left = std::max(left, std::fabs(sum[m] - x.current[m]));
        check(left < 1e-5 && std::any_of(x.events.begin(), x.events.end(), [](const auto& e) { return e.type == "csa"; }) && !same_csa(p.set.csa, c.set.csa), "explain: bilateral vira unilateral, o evento aparece e a soma fecha");
    }
    {  // a grade e a frequencia do CSA
        auto often = [&](int days, double mta = 0.0, int mpor = 10) { Csa c = csa(Both, 1e5, mta, mpor); c.margin_frequency_days = days; return c; };
        auto on = [&](GridKind g, const std::optional<Csa>& c, GenericConfig q) { q.grid = g; return official_run(s, set(c), q); };
        auto same = [](const SetRun& a, const SetRun& b) { return a.v == b.v && a.r.t == b.r.t && a.r.sets[0].epe == b.r.sets[0].epe && a.r.sets[0].pfe == b.r.sets[0].pfe; };
        const SetRun month = on(GridKind::FromCsa, often(21, 5e4), cfg), week = on(GridKind::FromCsa, often(5, 5e4), cfg), day = on(GridKind::FromCsa, often(1, 5e4), cfg);
        check(same(month, on(GridKind::Monthly, often(21, 5e4), cfg)) && same(on(GridKind::FromCsa, std::nullopt, cfg), none), "grade pelo CSA: mensal ou sem CSA = a grade mensal, digito a digito");
        check(same(day, on(GridKind::Daily, often(1, 5e4), cfg)), "grade pelo CSA: chamada diaria = a grade diaria, digito a digito");
        const SetRun fort = on(GridKind::FromCsa, often(10, 5e4), cfg);
        const auto grid = [](const SetRun& r) { return r.engine.config().grid; };
        check(grid(month) == GridKind::Monthly && grid(fort) == GridKind::Biweekly && grid(week) == GridKind::Weekly && grid(day) == GridKind::Daily, "grade pelo CSA: diaria, semanal, quinzenal e mensal, cada um na sua");
        auto count = [&](int step) { std::set<int> d; for (int x = 0; x < 756; x += step) d.insert(x); for (int x = 0; x < 756; x += 21) d.insert(x); return d.size() + 1; };
        check(month.r.t.size() == 37 && fort.r.t.size() == count(10) && week.r.t.size() == count(5) && day.r.t.size() == 757 && count(5) == 181, "datas em 3 anos: as da frequencia e as mensais");
        RatedSet two = set(often(21, 5e4));
        two.set.trades[1].csa = often(1), two.set.trades[1].csa->id = "outro";
        GenericConfig mix = cfg;
        mix.grid = GridKind::FromCsa;
        check(official_run(s, two, mix).engine.config().grid == GridKind::Daily, "grade pelo CSA: com dois CSAs, vale o de menor frequencia");
        bool dates = true, seven = false;
        for (int mpor : {10, 7}) {
            const SetRun r = on(GridKind::Daily, often(5, 0.0, mpor), cfg);
            const auto d = r.engine.dump_path(3);
            double held = 0.0;
            for (std::size_t e = 0; e < d.margin.size(); ++e) {
                const auto& m = d.margin[e];
                const int at = static_cast<int>(std::lround(d.t[e] * 252)) - mpor;
                if (m.status == MarginStatus::Settled) break;
                if (at < 0) { held = m.after; continue; }
                const int today = at + mpor;
                const bool ends = today == 504 || today == 630;  // vence um dos tres trades
                dates = dates && (m.status == MarginStatus::OffSchedule) == (at % 5 != 0 && !ends) && (m.status == MarginStatus::Released) == (at % 5 != 0 && ends) && (at % 5 == 0 || ends || m.after == held);
                seven = seven || (mpor == 7 && m.status == MarginStatus::Called);
                held = m.after;
            }
        }
        check(dates && seven, "chamada semanal na grade diaria: chama a cada 5 dias uteis, o colateral vale MPOR depois e fica parado entre as chamadas, com MPOR de 10 e de 7");
        GenericConfig q = cfg;
        q.n_paths = 4000, q.pfe = false;
        const double stale = on(GridKind::Daily, often(5), q).v[0], fresh = on(GridKind::FromCsa, often(1), q).v[0];
        check(stale > fresh, fmt("na grade diaria, chamar menos deixa mais risco: CVA de %.0f na semanal e %.0f na diaria", stale, fresh));
        {   // na grade de cada CSA, toda data tem colateral de MPOR dias: os CVAs ficam perto
            const double wk = on(GridKind::FromCsa, often(5), q).v[0], f = on(GridKind::FromCsa, often(10), q).v[0], m = on(GridKind::FromCsa, often(21), q).v[0];
            check(std::max({std::fabs(wk / fresh - 1.0), std::fabs(f / fresh - 1.0), std::fabs(m / fresh - 1.0)}) < 0.12, fmt("cada CSA na sua grade: CVA de %.0f na diaria, %.0f na semanal, ", fresh, wk) + fmt("%.0f na quinzenal e %.0f na mensal", f, m));
        }
        for (int days : {5, 10}) {   // toda data chama, com o MtM de t - MPOR dos trades vivos
            const Csa c = often(days);
            const auto d = on(GridKind::FromCsa, c, cfg).engine.dump_path(3);
            std::map<int, std::size_t> at;
            for (std::size_t e = 0; e < d.mtm.size(); ++e) at[static_cast<int>(std::lround(d.t[e] * 252))] = e;
            bool good = true;
            int seen = 0;
            for (const auto& [now, e] : at) {
                const auto& m = d.margin[e];
                if (now >= 10) good = good && (m.status == MarginStatus::Called || m.status == MarginStatus::Unchanged) && std::fabs(m.after - c.required(m.v_lag)) < 1e-6;
                if (now >= 10 && now < 504 && at.count(now - 10)) good = good && std::fabs(m.v_lag - d.mtm[at[now - 10]]) < 1e-6 * (1.0 + std::fabs(m.v_lag)), ++seen;
            }
            check(good && seen > 40, days == 5 ? "grade semanal: toda data tem chamada, com o MtM de t - MPOR" : "grade quinzenal: toda data tem chamada, com o MtM de t - MPOR");
        }
        RatedSet mixed = set(often(5));   // um CSA mensal num netting set semanal
        mixed.set.trades[1].csa = often(21), mixed.set.trades[1].csa->id = "outro";
        {
            GenericConfig z = cfg;
            z.grid = GridKind::FromCsa;
            const GenericEngine e = set_engine(s, s.market, mixed.rating, mixed.set, z);
            const auto d = e.dump_path(3);
            const std::size_t E = d.mtm.size();
            int calls = 0, last = -1;
            bool good = e.config().grid == GridKind::Weekly && d.margin.size() == 2 * E;
            for (std::size_t k = 0; good && k < E; ++k) {
                const int now = static_cast<int>(std::lround(d.t[k] * 252)), due = now < 10 ? -1 : (now - 10) / 21;
                const auto &a = d.margin[2 * k], &b = d.margin[2 * k + 1];
                const bool off_a = a.status == MarginStatus::OffSchedule, off_b = b.status == MarginStatus::OffSchedule;
                good = !(off_a && off_b);
                if (a.status == MarginStatus::Settled || b.status == MarginStatus::Settled) break;
                if (due > last) good = good && !off_a && !off_b, ++calls;
                else if (now >= 10) good = good && (off_a || off_b);
                last = due;
            }
            check(good && calls > 20, fmt("CSA mensal num netting set semanal: segue o proprio calendario, %.0f chamadas, na 1a data em que cada uma ja vale", double(calls)));
        }
        // Entre chamadas o colateral envelhece de 10 a 30 dias, e a exposicao cresce com a raiz da idade: media de raiz(d/10) = 1,39
        {
            GenericConfig z = q;
            z.grid = GridKind::Daily;
            auto profile = [&](int days) { Csa c = csa(Both); c.margin_frequency_days = days; return official_run(s, set(c), z); };
            const SetRun d = profile(1), m = profile(21);
            double low = 1e9, high = 0.0;
            for (int k = 1; k < 35; ++k) {
                double a = 0.0, b = 0.0;
                for (int j = 0; j < 21; ++j) a += m.r.sets[0].epe[21 * k + j], b += d.r.sets[0].epe[21 * k + j];
                low = std::min(low, a / b), high = std::max(high, a / b);
            }
            check(low > 1.0 && high < 1.7 && std::fabs(m.v[0] / d.v[0] / 1.39 - 1.0) < 0.05, fmt("CSA mensal na grade diaria: CVA %.2f vezes o do diario, mes a mes entre %.2f e %.2f, sem pico quando um trade vence", m.v[0] / d.v[0], low, high));
        }
        {   // vence um trade entre duas chamadas: o saldo vira o da ultima chamada, so com os que ficaram
            GenericConfig z = q;
            z.grid = GridKind::Daily;
            auto dump = [&](std::vector<GenericTrade> t) { RatedSet n = set(often(21, 0.0)); n.set.trades = std::move(t); return set_engine(s, s.market, n.rating, n.set, z).dump_path(7); };
            const auto t = trades();
            const auto all = dump(t), rest = dump({t[1], t[2]});
            const Csa c = often(21);
            const double left = c.required(rest.mtm[483]);  // a ultima chamada antes do dia 504 usou o MtM do dia 483
            check(all.margin[503].after != all.margin[504].after && all.margin[504].status == MarginStatus::Released && std::fabs(all.margin[504].after - left) < 1e-6 * std::fabs(left) && all.margin[505].after == all.margin[504].after,
                  "trade que vence entre duas chamadas: o colateral dele volta no dia, e o dos outros fica");
        }
        q = cfg, q.pfe = q.vega = false;
        double worst = 0.0;
        for (int days : {1, 5, 10, 21, 0}) {
            q.grid = days == 21 ? GridKind::Daily : GridKind::FromCsa;
            const RatedSet n = days ? set(often(days)) : mixed;
            const SetRun r = official_run(s, n, q);
            const std::size_t fx = s.market.scalar("USDBRL");
            auto at = [&](double k) { Snapshot z = s; z.market.scalars[fx].S0 *= 1.0 + k; return va4(set_engine(z, z.market, n.rating, n.set, q).run()); };
            const Va4 up = at(1e-6), dn = at(-1e-6);
            for (const auto& g : sensitivity_rows(r.engine, r.r))
                if (g.kind == "spot" && g.factor == "USDBRL")
                    for (int m = 0; m < 3; ++m) { const double b = (up[m] - dn[m]) / 2e-4; worst = std::max(worst, std::fabs(g.value[m] - b) / (std::fabs(b) + 1e-3 * r.v[0])); }
        }
        {   // com MTA, a fita inteira e o hibrido derivam a mesma recursao, com a mesma chamada usada em mais de uma data
            GenericConfig z = q;
            z.n_paths = 64, z.grid = GridKind::Daily, z.mta_smooth = 0.10;
            RatedSet n = set(often(21, 5e4));
            const GenericEngine e = set_engine(s, s.market, n.rating, n.set, z);
            const auto h = e.run(SensMode::Hybrid), t = e.run(SensMode::FullTape);
            double g = 0.0, big = 0.0;
            for (std::size_t c = 0; c < h.dcva.curve.size(); ++c)
                for (std::size_t k = 0; k < h.dcva.curve[c].size(); ++k) g = std::max(g, std::fabs(h.dcva.curve[c][k] - t.dcva.curve[c][k])), big = std::max(big, std::fabs(t.dcva.curve[c][k]));
            for (std::size_t k = 0; k < h.dcva.scalar.size(); ++k) g = std::max(g, std::fabs(h.dcva.scalar[k] - t.dcva.scalar[k]) / (1.0 + std::fabs(t.dcva.scalar[k])) * big);
            check(big > 0.0 && g < 1e-9 * big, fmt("deltas com MTA e vencimento entre chamadas: hibrido = fita (%.0e)", g / big));
        }
        for (int days : {1, 5, 21}) {   // MPOR 0: o colateral e o do proprio dia, e so sobra o que o threshold e o MTA deixam
            GenericConfig z = q;
            z.n_paths = 64, z.grid = GridKind::FromCsa;
            Csa zero = csa(Both, 0.0, 0.0, 0), left = csa(Both, 1e5, 0.0, 0);
            zero.margin_frequency_days = left.margin_frequency_days = days;
            const SetRun a = official_run(s, set(zero), z);
            const RatedSet n = set(left);
            const GenericEngine e = set_engine(s, s.market, n.rating, n.set, z);
            const auto h = e.run(SensMode::Hybrid), t = e.run(SensMode::FullTape);
            double g = 0.0, big = 0.0, idle = 0.0, epe = 0.0;
            for (std::size_t k = 0; k < h.dcva.scalar.size(); ++k) g = std::max(g, std::fabs(h.dcva.scalar[k] - t.dcva.scalar[k])), big = std::max(big, std::fabs(t.dcva.scalar[k])), idle = std::max(idle, std::fabs(a.r.dcva.scalar[k]));
            for (double x : h.sets[0].epe) epe = std::max(epe, x);
            check(std::max({std::fabs(a.v[0]), std::fabs(a.v[1]), std::fabs(a.v[2])}) < 1e-3 && idle < 1e-6 * big && h.cva > 0.0 && epe <= 1e5 + 1e-6 && big > 0.0 && g < 1e-9 * big,
                  fmt("MPOR 0, chamada a cada %.0f dias: VAs e deltas zero sem threshold; com ele, exposicao ate o threshold e hibrido = fita", double(days)));
        }
        std::printf("       delta de cambio, maior erro contra bump: %.1e\n", worst);
        check(worst < 1e-2, "deltas nas grades diaria, semanal e quinzenal, com CSA mensal na diaria e na semanal = bump");
        RatedSet old = set(often(5, 5e4));
        old.set.trades.resize(1);
        const QuoteTrade add{trades()[1], "Pre x CDI", 3e7, 3.0};
        RatedSet all = old;
        all.set.trades.push_back(add.trade);
        q = cfg, q.grid = GridKind::FromCsa;
        const auto shocks = standard_shocks(s, "BBB");
        const Quote z = price_quote(s, old, {add}, q, shocks);
        const SetRun r = official_run(s, all, q);
        const Stress apart = price_stress(s, old, {add}, q, shocks);
        bool ok = z.after == r.v && z.dates + 1 == r.r.t.size() && z.t.size() == 36 && z.epe_after == at_months(r.r, r.r.sets[0].epe) && z.pfe_after == r.r.sets[0].pfe && z.epe_before.size() == 36 && z.pfe_alone.size() == 36 && apart.scenarios.size() == z.scenarios.size();
        for (std::size_t k = 0; ok && k < apart.scenarios.size(); ++k) ok = apart.scenarios[k].incremental == z.scenarios[k].incremental;
        check(ok, "cotacao com CSA semanal: = rodada oficial, perfis de EPE e PFE nos mesmos meses, e o estresse a parte da os mesmos numeros");
    }
    std::printf("\n%s\n", g_failures ? (std::to_string(g_failures) + " FALHA(S)").c_str() : "TUDO OK");
    return g_failures != 0;
} catch (const std::exception& e) {
    std::printf("[FALHOU] excecao: %s\n", e.what());
    return 1;
}
