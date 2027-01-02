// SOFR com vol própria (CurveRiskFactors::discounted_by): a curva projetada deixa de andar colada na que desconta.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <string>

#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/hjm_calibration.hpp"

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
static bool throws(const std::function<void()>& f, const char* part) {
    try { f(); } catch (const std::exception& e) { return std::string(e.what()).find(part) != std::string::npos; }
    return false;
}
constexpr auto Cap = RateOption::Cap, Floor = RateOption::Floor;

// Cada fator da SOFR = rho x o mesmo fator da USD + um pedaço só dela. Números inventados
static GenericMarket own(GenericMarket m, double rho, double scale) {
    auto vol = m.curves[m.curve("USD")].vol;
    for (auto& r : vol)
        for (double& v : r) v *= scale;
    const std::size_t K = vol.size(), n0 = m.corr.size(), n = n0 + K;
    give_own_vol(m, "SOFR", std::move(vol));
    std::vector<std::string> names(n0);
    for (const auto& [w, i] : m.corr.index()) names[i] = w;
    std::vector<double> R(n * n, 0.0);
    for (std::size_t i = 0; i < n0; ++i)
        for (std::size_t j = 0; j < n0; ++j) R[i * n + j] = m.corr.rho(names[i], names[j]);
    auto usd = [](std::size_t k) { return "USD#" + std::to_string(k); };
    for (std::size_t k = 0; k < K; ++k) {
        for (std::size_t j = 0; j < n0; ++j) R[(n0 + k) * n + j] = R[j * n + n0 + k] = rho * m.corr.rho(usd(k), names[j]);
        for (std::size_t j = 0; j < K; ++j) R[(n0 + k) * n + n0 + j] = j == k ? 1.0 : rho * rho * m.corr.rho(usd(k), usd(j));
    }
    for (std::size_t k = 0; k < K; ++k) names.push_back("SOFR#" + std::to_string(k));
    m.corr = CorrelationData(names, R);
    return m;
}
static GenericMarket glued(double years = 4.0) {
    sample::Size z;
    z.years = years;
    GenericMarket m = sample::market(z);
    m.curves.push_back(derived_curve("SOFR", "USD", std::vector<double>(m.curves[0].f0.size(), -0.003)));
    return m;
}
static GenericNettingSet one(std::vector<GenericTrade> t) {
    GenericNettingSet n;
    n.id = "NS", n.trades = std::move(t), n.hazard = StepCurve{{1, 3}, {0.03, 0.04, 0.05}};
    return n;
}

static int run() {
    const GenericMarket base = glued(), m = own(base, 0.75, 0.8);
    const std::size_t DI = m.curve("DI"), US = m.curve("USD"), SO = m.curve("SOFR"), X = m.scalar("USDBRL");
    const double fx = m.scalars[X].S0, N = 1e7;
    GenericConfig cfg;
    cfg.n_paths = 64, cfg.event_nodes = cfg.stable_draws = true, cfg.pfe = false, cfg.own.hazard = flat_curve(0.015);
    const std::vector<GenericTrade> book{sofr_vs_cdi("a", "SOFR", "USDBRL", "1D", 0.002, 2.0, N / fx, N, true), sofr_vs_cdi("b", "SOFR", "USDBRL", "3M", -0.001, 1.75, N / fx, 1.02 * N, false),
                                         sofr_option("c", "SOFR", "USDBRL", "3M", Cap, 0.037, 1.75, N / fx), sofr_option("d", "SOFR", "USDBRL", "1D", Floor, 0.035, 2.0, -N / fx, 0.5)};

    {  // a mesma vol e correlação quase 1 têm de repetir a SOFR colada na USD, cenário a cenário
        const GenericMarket same = own(base, 1.0 - 1e-13, 1.0);
        double worst = 0.0, moved = 0.0;
        for (const auto& t : book)
            for (std::size_t s = 0; s < 32; ++s) {
                const auto a = GenericEngine(base, {one({t})}, {}, cfg).dump_path(s), b = GenericEngine(same, {one({t})}, {}, cfg).dump_path(s), c = GenericEngine(m, {one({t})}, {}, cfg).dump_path(s);
                for (std::size_t i = 0; i < a.mtm.size(); ++i) worst = std::max(worst, std::fabs(a.mtm[i] - b.mtm[i]) / N), moved = std::max(moved, std::fabs(a.mtm[i] - c.mtm[i]) / N);
            }
        check(worst < 1e-7 && moved > 1e-3, fmt("vol igual a da USD e correlacao 1: os mesmos cenarios da SOFR sem vol (%.0e do notional; com vol propria, ate %.1f%%)", worst, 100 * moved));
        double mtm = 0.0;
        for (int k = 0; k < 2; ++k) mtm = std::max(mtm, std::fabs(GenericEngine(base, {one({book[k]})}, {}, cfg).dump_path(0).mtm[0] - GenericEngine(m, {one({book[k]})}, {}, cfg).dump_path(0).mtm[0]));
        check(mtm < 1e-6, fmt("o MtM de hoje dos swaps de SOFR nao muda (R$ %.0e)", mtm));
    }
    {  // contra o contrato simulado, sem fórmula: acumula ou fixa, exerce, converte e desconta
        GenericConfig big = cfg;
        big.n_paths = 40000, big.intramonth = false;
        double worst = 0.0;
        std::string line;
        std::vector<GenericTrade> cases;
        for (const char* tn : {"1D", "6M"}) {
            GenericFloatLeg l;
            l.curve = "SOFR", l.scalar = "USDBRL", l.notional = N / fx, l.tenor = tn, l.pay_dates = {0.5, 1.0, 1.5, 2.0};
            GenericTrade t;
            t.id = "leg", t.floats = {l};
            cases.push_back(t);
            for (double k : {0.034, 0.042}) cases.push_back(sofr_option("cap", "SOFR", "USDBRL", tn, Cap, k, 2.0, N / fx, 0.5));
            cases.push_back(sofr_option("floor", "SOFR", "USDBRL", tn, Floor, 0.036, 2.0, N / fx, 0.5));
        }
        for (const auto& t : cases) {
            const GenericEngine e(m, {one({t})}, {}, big);
            const auto& l = t.floats[0];
            const bool term = l.tenor != "1D";
            double s1 = 0.0, s2 = 0.0;
            for (std::size_t s = 0; s < big.n_paths; s += 2) {
                double pair = 0.0;
                for (std::size_t a = 0; a < 2; ++a) {
                    std::map<int, double> acc, fixed, B, spot;
                    double lnp = 0.0, rate = 0.0;
                    int before = 0;
                    e.observe_scenario(s + a, [&](const GenericEngine::MarketView& v) {
                        const int d = e.nodes()[v.node];
                        lnp += rate * (d - before) / double(kDaysPerYear), before = d;
                        acc[d] = lnp, B[d] = v.log_b, spot[d] = v.spot(X);
                        const std::size_t b = static_cast<std::size_t>(d / kDaysPerBucket);
                        rate = b < m.curves[SO].f0.size() ? (*v.f)[SO][b] : 0.0;
                        double S = l.start;
                        for (double E : l.pay_dates) {
                            const int ds = int(std::lround(S * 252)), de = int(std::lround(E * 252));
                            if (term && d == std::max(0, ds - 2)) fixed[de] = v.bond(SO, ds) / v.bond(SO, de);
                            S = E;
                        }
                    });
                    double S = l.start;
                    for (double E : l.pay_dates) {
                        const int ds = int(std::lround(S * 252)), de = int(std::lround(E * 252));
                        const double R = term ? fixed.at(de) : std::exp(acc.at(de) - acc.at(ds)), K = 1 + l.strike * 365.0 / 360 * (E - S);
                        const double pay = l.option == RateOption::None ? R - 1 + (E == l.pay_dates.back()) : std::max((l.option == Cap ? 1 : -1) * (R - K), 0.0);
                        pair += 0.5 * l.notional * pay * spot.at(de) * std::exp(-B.at(de));
                        S = E;
                    }
                }
                s1 += pair, s2 += pair * pair;
            }
            const double n = double(big.n_paths / 2), mean = s1 / n, se = std::sqrt((s2 / n - mean * mean) / n), v = e.dump_path(0).mtm[0];
            worst = std::max(worst, std::fabs(v - mean) / se);
            line += fmt("%.0f x %.0f; ", v, mean);
        }
        std::printf("        formula x contrato simulado, R$: %s\n", line.c_str());
        check(worst < 3.5, fmt("8 pernas, caps e floors de SOFR 1D e Term: a formula bate com o contrato simulado (pior: %.1f erros padrao)", worst));
    }
    {  // o drift zera o viés de cada forward mensal; num período de vários meses sobra uma convexidade que o preço ignora. Conta à parte
        const GenericMarket u = own(glued(12.0), 0.75, 0.8);
        const auto &p = u.curves[u.curve("SOFR")].vol, &f = u.curves[u.curve("USD")].vol;
        const double h = 1.0 / 12.0;
        auto bias = [&](int s, int e) {  // da taxa, em bp ao ano
            double K = 0.0;
            for (int l = 0; l < s; ++l) {
                std::vector<double> D(p.size(), 0.0), A(f.size(), 0.0);
                double drift = 0.0;
                for (int j = l + 1; j < e; ++j) {
                    for (std::size_t b = 0; b < p.size() && j >= s; ++b)
                        for (std::size_t a = 0; a < f.size(); ++a) drift += h * p[b][j - l] * u.corr.rho("SOFR#" + std::to_string(b), "USD#" + std::to_string(a)) * (A[a] + 0.5 * h * f[a][j - l]);
                    for (std::size_t a = 0; a < f.size(); ++a) A[a] += h * f[a][j - l];
                    for (std::size_t b = 0; b < p.size() && j >= s; ++b) D[b] += h * p[b][j - l];
                }
                for (std::size_t b = 0; b < p.size(); ++b) {
                    for (std::size_t a = 0; a < f.size(); ++a) drift -= D[b] * u.corr.rho("SOFR#" + std::to_string(b), "USD#" + std::to_string(a)) * A[a];
                    for (std::size_t a = 0; a < p.size(); ++a) drift += 0.5 * D[b] * u.corr.rho("SOFR#" + std::to_string(b), "SOFR#" + std::to_string(a)) * D[a];
                }
                K += h * drift;
            }
            return 1e4 * K / (h * (e - s));
        };
        std::printf("        vies ignorado na taxa, bp ao ano (3M, 6M, 12M):");
        double worst = 0.0;
        for (int y : {1, 5, 10}) {
            std::printf(" em %d anos %.3f %.3f %.3f;", y, bias(12 * y, 12 * y + 3), bias(12 * y, 12 * y + 6), bias(12 * y, 12 * y + 12));
            worst = std::max(worst, std::fabs(bias(12 * y, 12 * y + 12)));
        }
        std::printf("\n");
        check(std::fabs(bias(60, 61)) < 1.0 / 60 * worst + 0.02 && worst < 1.0, fmt("convexidade que sobra em periodos longos: menos de 1 bp na taxa (pior: %.2f bp)", worst));
    }
    for (int kase = 0; kase < 3; ++kase) {  // sensibilidades
        auto n = one(book);
        if (kase == 1) n.csa = sample::csa(sample::CsaKind::Threshold, 0.0);
        GenericMarket k = m;
        if (kase == 2) set_vol_term(k.scalars[X], {0.5, 1.0}, {0.11, 0.16, 0.13});  // o ajuste quanto muda de faixa
        GenericConfig q = cfg;
        q.n_paths = 32, q.vega = true;
        const GenericEngine e(k, {n}, {}, q);
        const auto h = e.run(SensMode::Hybrid), f = e.run(SensMode::FullTape);
        double gap = 0.0, bump_gap = 0.0, sofr = 0.0;
        auto cmp = [&](const State& a, const State& b) {
            for (std::size_t c = 0; c < a.curve.size(); ++c) {
                double d = 0.0, s = 1e-9;
                for (std::size_t j = 0; j < a.curve[c].size(); ++j) d = std::max(d, std::fabs(a.curve[c][j] - b.curve[c][j])), s = std::max(s, std::fabs(b.curve[c][j]));
                gap = std::max(gap, d / s);
            }
            gap = std::max(gap, std::fabs(a.scalar[X] / b.scalar[X] - 1));
        };
        auto cmpv = [&](const VolState& a, const VolState& b) {
            for (std::size_t c = 0; c < a.curve.size(); ++c)
                for (std::size_t i = 0; i < a.curve[c].size(); ++i) {
                    double d = 0.0, s = 1e-9;
                    for (std::size_t j = 0; j < a.curve[c][i].size(); ++j) d = std::max(d, std::fabs(a.curve[c][i][j] - b.curve[c][i][j])), s = std::max(s, std::fabs(b.curve[c][i][j]));
                    gap = std::max(gap, d / s);
                    if (c == SO) sofr = std::max(sofr, s);
                }
            gap = std::max(gap, std::fabs(a.scalar[X] / b.scalar[X] - 1));
        };
        cmp(h.dcva, f.dcva), cmp(h.dfva, f.dfva), cmp(h.ddva, f.ddva), cmpv(h.vcva, f.vcva), cmpv(h.vfva, f.vfva), cmpv(h.vdva, f.vdva);
        for (std::size_t c : {DI, US, SO}) {
            State dir = e.zero_state();
            for (std::size_t j = 0; j < dir.curve[c].size(); ++j) dir.curve[c][j] = 1.0 + 0.3 * std::sin(double(j));
            State up = axpy(e.state(), 1e-6, dir), dn = axpy(e.state(), -1e-6, dir);
            bump_gap = std::max(bump_gap, std::fabs((e.run(SensMode::None, &up).cva - e.run(SensMode::None, &dn).cva) / 2e-6 / dot(h.dcva, dir) - 1));
            VolState v = e.zero_vols();
            for (auto& row : v.curve[c])
                for (std::size_t j = 1; j < row.size(); ++j) row[j] = 0.01 * (1 + 0.5 * std::cos(double(j)));
            bump_gap = std::max(bump_gap, std::fabs((e.with_vols(v, 1e-5).run().cva - e.with_vols(v, -1e-5).run().cva) / 2e-5 / dot(h.vcva, v) - 1));
        }
        const char* name[3] = {"sem CSA", "com CSA", "dolar com vol por prazo"};
        check(gap < 1e-9 && bump_gap < 2e-4 && sofr > 1.0, std::string(name[kase]) + fmt(": deltas e vegas do hibrido = fita (%.0e) = motor refeito (%.0e), com vega de SOFR", gap, bump_gap));
    }
    {  // explain: a SOFR tem linha própria de curva e de vol, e nada sobra
        sample::DailyBooks w({2}, 7);
        const GenericConfig d = sample::daily_config(100);
        Snapshot a = w.now(), b = w.next(false);
        a.market.curves.push_back(derived_curve("SOFR", "USD", std::vector<double>(a.market.curves[0].f0.size(), -0.003)));
        b.market.curves.push_back(derived_curve("SOFR", "USD", std::vector<double>(b.market.curves[0].f0.size(), -0.0032)));
        a.market = own(a.market, 0.75, 0.8), b.market = own(b.market, 0.75, 0.82);
        a.pfe.reset(), b.pfe.reset();
        RatedSet p = a.books[0].sets[0];
        p.set.trades.push_back(sofr_option("CAP", "SOFR", "USDBRL", "3M", Cap, 0.035, 1.5, N / 5));
        p.set.trades.push_back(sofr_vs_cdi("SWP", "SOFR", "USDBRL", "1D", 0.002, 2.0, N / fx, N, true));
        a.books = {Book{"CARTEIRA_1", {p}}};
        RatedSet c = p;
        c.set.trades.clear();
        for (const auto& t : p.set.trades)
            if (auto x = age(t, 1, b.market, a.market)) c.set.trades.push_back(std::move(*x));
        b.books = {Book{"CARTEIRA_1", {c}}};
        const SetRun pr = official_run(a, p, d), cr = official_run(b, c, d);
        const auto moves = market_moves(a, b);
        const SetExplain x = explain_set(a, &p, &pr, b, &c, &cr, moves, d);
        double close = 0.0, other = 0.0;
        for (std::size_t q = 0; q < 4; ++q) {
            double s = x.previous[q] - x.current[q];
            for (const auto& r : x.rows) {
                s += r.actual[q];
                if (r.effect == Effect::Other) other = std::max(other, std::fabs(r.actual[q]));
            }
            close = std::max(close, std::fabs(s));
        }
        bool curve = false, vol = false;
        for (const auto& r : moves) curve |= r.kind == "curve" && r.factor == "SOFR", vol |= r.kind == "curve_vol" && r.factor == "SOFR#0";
        check(close < 1e-6 && other < 1e-6 && curve && vol, fmt("explain: D-1 + efeitos = D (%.0e), nada em 'other' (%.0e), com a SOFR nas variacoes de curva e de vol", close, other));
    }
    {  // PFE: a SOFR anda com a vol histórica, e o cap vale pela dos preços
        const GenericMarket quiet = own(base, 0.75, 0.4);
        const auto t = sofr_option("t", "SOFR", "USDBRL", "3M", Cap, 0.036, 2, N);
        const GenericEngine e(simulation_market(m, real_world(m, quiet)), {one({t})}, {}, cfg);
        const double v = GenericEngine(m, {one({t})}, {}, cfg).dump_path(0).mtm[0], low = GenericEngine(quiet, {one({t})}, {}, cfg).dump_path(0).mtm[0];
        check(std::fabs(e.dump_path(0).mtm[0] / v - 1) < 1e-12 && low < 0.8 * v, "PFE com vol historica da SOFR: o cap continua apreçado com a vol dos VAs");
        check(throws([&] { real_world(m, base); }, "vol propria em um mercado"), "vol propria so em um dos dois mercados: recusado");
    }
    {  // arquivo de mercado: ida e volta
        GenericMarket w = m;
        w.vol_source = "historica";
        std::erase_if(w.scalars, [](const auto& s) { return !s.drift.rate_differential; });
        const std::string path = (std::filesystem::temp_directory_path() / "xva_sofr_vol_test.txt").string();
        write_market(path, "2030-01-02", w, {"numeros inventados"});
        const GenericMarket r = read_market(path).market;
        std::filesystem::remove(path);
        const auto &q = r.curves[r.curve("SOFR")], &o = w.curves[SO];
        double worst = 0.0;
        for (std::size_t j = 0; j < o.f0.size(); ++j) worst = std::max(worst, std::fabs(q.f0[j] - o.f0[j]));
        const double a = GenericEngine(w, {one(book)}, {}, cfg).run().cva, b = GenericEngine(r, {one(book)}, {}, cfg).run().cva;
        check(q.discounted_by == "USD" && worst < 1e-11 && std::fabs(b / a - 1) < 1e-8, fmt("arquivo de mercado: gravar e ler da o mesmo CVA (%.0e)", std::fabs(b / a - 1)));
    }
    {  // recusas
        auto engine = [&](GenericMarket k) { return [&, k] { GenericEngine(k, {one(book)}, {}, cfg); }; };
        GenericMarket di = m, disc = m, self = m, plain = m;
        di.curves[SO].discounted_by = "DI", self.curves[SO].discounted_by = "SOFR", plain.curves[SO].discounted_by.clear();
        disc.scalars[X].drift.foreign = "SOFR";
        GenericTrade fixed = fixed_vs_cdi("t", "DI", 0.12, 1, N, false);
        fixed.flows[0].curve = "SOFR";
        check(throws(engine(di), "bases diferentes") && throws(engine(disc), "so de projecao") && throws(engine(self), "discounted_by") && throws(engine(plain), "bases diferentes") &&
                  throws([&] { GenericEngine(m, {one({fixed})}, {}, cfg); }, "de projecao") && throws([&] { GenericMarket k = m; give_own_vol(k, "SOFR", {}); }, "ja tem vol"),
              "recusa projecao com outro desconto, sem desconto, e curva de projecao usada para descontar");
    }
    std::printf(g_failures ? "\n%d FALHA(S)\n" : "\nTUDO OK (%d falhas)\n", g_failures);
    return g_failures != 0;
}

int main() {
    try {
        return run();
    } catch (const std::exception& e) {
        std::printf("[FALHOU] excecao: %s\n", e.what());
        return 1;
    }
}
