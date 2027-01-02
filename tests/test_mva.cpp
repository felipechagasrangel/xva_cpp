// MVA (gmc/initial_margin.hpp): a conta à mão de docs/conceitos/mva.md, as sensibilidades e o explain.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/generic_mc.hpp"
#include "qf/xasset/generic_mc_sample.hpp"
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
static double gap(double a, double b) { return std::fabs(a - b) / (1e-12 + std::fabs(b)); }
static double dist(const Vas& a, const Vas& b) {
    double d = 0.0;
    for (std::size_t m = 0; m < a.size(); ++m) d = std::max(d, std::fabs(a[m] - b[m]));
    return d;
}
template <class F>
static bool refuses(F&& f, const std::string& word) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        return std::string(e.what()).find(word) != std::string::npos;
    }
    return false;
}
static bool same_four(const GenericResult& a, const GenericResult& b) { return a.cva == b.cva && a.dva == b.dva && a.fca == b.fca && a.fba == b.fba && a.colva == b.colva; }

static void by_hand() {  // docs/conceitos/mva.md: 10 milhões por 2 anos, um período por ano
    GenericMarket m;
    m.numeraire = "DI";
    m.curves.resize(1);
    m.curves[0].name = "DI", m.curves[0].f0.assign(24, 0.10);
    State s0;
    s0.curve = {m.curves[0].f0};
    GenericResult r;
    r.t = {0.0, 1.0, 2.0};
    r.sets.resize(1), r.funding.resize(1);
    for (auto* v : {&r.sets[0].epe, &r.sets[0].ene, &r.sets[0].col_rec, &r.sets[0].col_post, &r.funding[0].epe, &r.funding[0].ene}) v->assign(2, 0.0);
    XvaCurves c;
    c.hazard = {flat_curve(0.02)}, c.lgd = {0.6}, c.own.hazard = flat_curve(0.01), c.fund = {flat_curve(0.012), flat_curve(0.004)};
    margin_profile({{0.0}, {10e6}, {0.002}, ""}, m, s0, r.t, r.sets[0]);
    const double v = integrate(r, c).total.mva;
    check(std::fabs(v - 187809.54) < 0.01, fmt("conta a mao: 10 mi por 2 anos, MVA de %.2f", v));
    r.sets[0].im.clear(), r.sets[0].im_paid.clear();
    margin_profile({{0.0, 0.5}, {10e6, 4e6}, {0.002, 0.002}, ""}, m, s0, r.t, r.sets[0]);
    const double step = integrate(r, c).total.mva;
    check(gap(step, 0.010 * (7e6 + 4e6 * std::exp(-0.13))) < 1e-13, fmt("a margem cai no meio do periodo: vale a media do periodo (%.2f)", step));
}

static void engine() {
    const auto mkt = sample::market({});
    auto book = sample::portfolio({}, sample::CsaKind::Threshold);
    FundingCurves fund;
    GenericConfig cfg;
    cfg.n_paths = 400, cfg.pfe = false, cfg.vega = true, cfg.own.hazard = flat_curve(0.01);
    cfg.funding_collateral = FundingCollateral::FromCsa, cfg.col_spread_rec = cfg.col_spread_post = flat_curve(0.001);
    auto run = [&](const std::vector<GenericNettingSet>& b) { return GenericEngine(mkt, b, fund, cfg).run(SensMode::Hybrid); };
    const auto base = run(book);
    check(base.mva == 0.0 && base.sets[0].im.empty() && dot(base.dmva, base.dmva) == 0.0 && base.total() == base.cva - base.dva + base.fca - base.fba + base.colva, "sem margem inicial: MVA, gradiente e efeito no total sao exatamente zero");
    book[0].margin = InitialMargin{{0.0, 1.0}, {5e6, 2e6}, {0.001, 0.0}, ""};
    const auto one = run(book);
    check(one.mva > 0.0 && same_four(one, base) && dot(axpy(one.dfva, -1.0, base.dfva), axpy(one.dfva, -1.0, base.dfva)) == 0.0, fmt("a margem nao muda CVA, DVA, FVA e ColVA em nenhum bit, mesmo com reuso no CSA (MVA %.0f)", one.mva));
    check(gap(one.total(), base.total() + one.mva) < 1e-14 && one.sets[0].mva == one.mva, "o MVA entra somado no total");
    {  // soma fechada, com as curvas da amostra
        const auto& f = mkt.curves[mkt.curve(mkt.numeraire)].f0;
        double hand = 0.0;
        for (std::size_t e = 0; e + 1 < one.t.size(); ++e) {
            const double t = one.t[e], dt = one.t[e + 1] - t;
            double I = 0.0;
            for (int j = 0; j < static_cast<int>(std::lround(t * 12)); ++j) I += f[j] / 12.0;
            const bool early = t < 1.0 - 1e-9;
            hand += (early ? 5e6 : 2e6) * (fund.borrow.at(t) - (early ? 0.001 : 0.0)) * std::exp(-I - book[0].hazard.integral(t) - 0.01 * t) * dt;
        }
        check(gap(one.mva, hand) < 1e-12, fmt("motor = soma fechada refeita fora dele (%.6f e %.6f)", one.mva, hand));
    }
    auto twice = book;
    for (double& a : twice[0].margin->amount) a *= 2.0;
    check(gap(run(twice).mva, 2.0 * one.mva) < 1e-14, "o dobro da margem: o dobro do MVA");
    auto paid = book;
    paid[0].margin = InitialMargin{{0.0}, {5e6}, {0.012}, ""};
    check(std::fabs(run(paid).mva) < 1e-9, "remuneracao igual ao spread de funding: MVA zero");

    // Sensibilidades contra refazer o motor inteiro
    book[0].margin->pair = "USDBRL", book[0].margin->amount = {1e6, 4e5};
    const GenericEngine e(mkt, book, fund, cfg);
    const auto r = e.run(SensMode::Hybrid);
    check(same_four(r, base) && r.mva > 0.0, "margem em dolar: o resto continua igual");
    double worst = 0.0;
    std::size_t moved = 0;
    for (std::size_t c = 0; c < mkt.curves.size(); ++c)
        for (std::size_t j = 0; j < e.active_buckets(); j += 5) {
            State d = e.zero_state();
            d.curve[c][j] = 1.0;
            const double num = bump(e, d, 1e-5).dmva;
            worst = std::max(worst, std::fabs(num - r.dmva.curve[c][j]) / r.mva), moved += num != 0.0;
        }
    State d = e.zero_state();
    d.scalar[mkt.scalar("USDBRL")] = 1.0;
    worst = std::max(worst, gap(bump(e, d, 1e-4).dmva, r.dmva.scalar[mkt.scalar("USDBRL")]));
    check(worst < 1e-7 && moved > 5, fmt("gradiente em juros e dolar = diferenca central (pior %.1e)", worst));
    const auto c0 = e.xva_curves();
    double spread = 0.0;
    auto compare = [&](double quick, const std::vector<GenericNettingSet>& b, const FundingCurves& f, const GenericConfig& g) { spread = std::max(spread, std::fabs(quick - (GenericEngine(mkt, b, f, g).run().mva - r.mva)) / r.mva); };
    for (std::size_t b = 0; b < 3; ++b) {
        auto f = fund;
        f.borrow.values[b] += 1e-4, f.lend.values[b] += 1e-4;
        compare(ftp01(r, c0)[b].mva, book, f, cfg);
        auto k = book;
        k[0].hazard.values[b] += 1e-4 / k[0].lgd;
        compare(cr01(r, c0, 0)[b].mva, k, fund, cfg);
    }
    auto g = cfg;
    g.own.hazard.values[0] += 1e-4 / g.own.lgd;
    compare(own_cr01(r, c0)[0].mva, book, fund, g);
    check(spread < 1e-12 && ftp01(r, c0)[0].mva > 0.0 && cr01(r, c0, 0)[0].mva < 0.0, fmt("ftp01, cr01 e own_cr01 sem simular = motor refeito (pior %.1e)", spread));

    auto bad = [&](InitialMargin q, const char* word) {
        auto b = book;
        b[0].margin = std::move(q);
        return refuses([&] { GenericEngine(mkt, b, fund, cfg); }, word);
    };
    check(bad({{}, {}, {}, ""}, "vazio") && bad({{0.5}, {1.0}, {0.0}, ""}, "comecar hoje") && bad({{0.0, 0.0}, {1.0, 2.0}, {0.0, 0.0}, ""}, "fora de ordem") && bad({{0.0}, {-1.0}, {0.0}, ""}, "negativo") && bad({{0.0}, {1.0}, {0.0}, "EQ1"}, "nao e um cambio"),
          "perfil invalido e recusado com o motivo");
    auto jump = book;
    jump[0].fx_jump = {"USDBRL", 0.2};
    const auto j = GenericEngine(mkt, jump, fund, cfg).run();
    double lower = 0.0;
    for (std::size_t n = 0; n + 1 < j.t.size(); ++n) lower = std::max(lower, std::fabs(j.sets[0].im[n] / r.sets[0].im[n] - std::exp(-0.2 * book[0].hazard.integral(j.t[n]))));
    check(lower < 1e-14 && j.mva < r.mva, "margem em dolar e salto do dolar no default: enquanto o cliente vive, o dolar fica exp(-salto x H) abaixo");
    Extinguisher third;
    third.name = "TERCEIRO", third.hazard = flat_curve(0.02), third.fx_jump = {"USDBRL", 0.2};
    jump[0].fx_jump = {}, jump[0].references = {third};
    check(refuses([&] { GenericEngine(mkt, jump, fund, cfg); }, "terceiro"), "margem em dolar e salto no default de um terceiro: recusa em vez de errar");
}

static void explain() {
    const GenericConfig cfg = sample::daily_config(300);
    sample::DailyBooks w({4}, 11);
    Snapshot d0 = w.now(), d1 = w.next(false);
    auto one = [&](const Snapshot& a, const Snapshot& b, std::size_t n) {
        const RatedSet &p = a.books[0].sets[n], &c = b.books[0].sets[n];
        const SetRun pr = official_run(a, p, cfg), cr = official_run(b, c, cfg);
        return explain_set(a, &p, &pr, b, &c, &cr, market_moves(a, b), cfg);
    };
    auto row = [](const SetExplain& x, Effect e) {
        for (const auto& r : x.rows)
            if (r.effect == e) return &r;
        return static_cast<const ExplainRow*>(nullptr);
    };
    const int days = d1.day - d0.day;
    double close = 0.0, rest = 0.0, slip = 0.0, move = 0.0, others = 0.0, change = 0.0, noise = 0.0;
    bool quiet = true, named = true;
    for (std::size_t n = 0; n < d0.books[0].sets.size(); ++n) {
        const auto plain = one(d0, d1, n);
        Snapshot a = d0, b = d1;
        const InitialMargin q{{0.0, 0.25, 1.0}, {1e6, 8e5, 3e5}, {0.001, 0.001, 0.001}, n % 2 ? "USDBRL" : ""};
        a.books[0].sets[n].set.margin = q;
        b.books[0].sets[n].set.margin = roll_margin(q, days);  // o perfil previsto ontem se realizou
        const auto x = one(a, b, n);
        Vas sum = x.previous;
        for (const auto& r : x.rows) add(sum, r.actual);
        close = std::max(close, dist(sum, x.current)), rest = std::max(rest, std::fabs(row(x, Effect::Other)->actual[4]));
        quiet = quiet && !row(x, Effect::Margin) && std::none_of(x.events.begin(), x.events.end(), [](const auto& e) { return e.type == "margin"; });
        const DayFiles& f = x.files;
        slip = std::max(slip, std::fabs(f.explain_market()[4] - f.hedge_dv01[4] - f.hedge_spot[4] - f.hedge_funding[4])), move = std::max(move, std::fabs(f.explain_market()[4]));
        for (std::size_t m = 0; m < 4; ++m) others = std::max(others, std::fabs(f.market[m] - plain.files.market[m]) + std::fabs(f.pd[m] - plain.files.pd[m]) + std::fabs(x.current[m] - plain.current[m]));
        // agora o perfil mudou de verdade
        for (double& v : b.books[0].sets[n].set.margin->amount) v *= 1.5;
        const auto y = one(a, b, n);
        Vas all = y.previous;
        for (const auto& r : y.rows) add(all, r.actual);
        close = std::max(close, dist(all, y.current));
        const auto* r = row(y, Effect::Margin);
        named = named && r && !y.events.empty() && y.events.back().type == "margin" && !r->hedgeable;
        if (r) change = std::max(change, std::fabs(r->actual[4] - y.current[4] / 3.0)), noise = std::max(noise, std::fabs(r->actual[0]) + std::fabs(r->actual[2]));
        rest = std::max(rest, std::fabs(row(y, Effect::Other)->actual[4]));
        change = std::max(change, std::fabs(y.files.slippage()[4] - x.files.slippage()[4]));
    }
    check(close < 1e-6 && rest < 1e-9, fmt("explain com MVA fecha, e 'other' e zero no MVA (%.0e)", rest));
    check(quiet, "perfil que so andou um dia nao gera linha nem evento");
    check(others == 0.0, "theta, market e pd dos outros VAs nao mudam com a margem");
    check(slip < 0.02 * move && move > 1.0, fmt("DV01, dolar e funding de ontem explicam o MVA: sobra %.4f de %.2f", slip, move));
    check(named && change < 1e-6 && noise == 0.0, "perfil novo: linha propria, com um terco do MVA final, e nada no slippage");
    {  // períodos e cotação
        auto s = d0.books[0].sets[0];
        s.set.margin = InitialMargin{{0.0}, {1e6}, {0.0}, ""};
        const SetRun r = official_run(d0, s, cfg);
        double sum = 0.0;
        for (const auto& p : xva_profile(r.r, r.engine.xva_curves())) sum += p.v[4];
        check(gap(sum, r.r.mva) < 1e-12, "o MVA por periodo soma o MVA");
        const Quote k = price_quote(d0, s, {{fixed_vs_cdi("NOVO", "DI", 0.14, 2.0, 2e7, true), "Swap", 2e7, 2.0, {}}}, cfg, {});
        check(k.before[4] == 0.0 && k.incremental()[4] == 0.0 && k.before[0] == r.v[0], "cotacao: o MVA fica fora, antes e depois");
        const auto st = stress_set(d0, s, r, cfg);
        const auto up = std::find_if(st.begin(), st.end(), [](const auto& q) { return q.scenario == "Funding +25 bp"; });
        check(up != st.end() && up->v[4] > r.r.mva, "estresse: funding mais caro aumenta o MVA");
    }
}

int main() {
    by_hand();
    engine();
    explain();
    std::printf("%s (%d falhas)\n", g_failures ? "HA FALHAS" : "TUDO OK", g_failures);
    return g_failures ? 1 : 0;
}
