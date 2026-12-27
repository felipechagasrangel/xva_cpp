// Vol de cambio por prazo no motor (preco, martingal, vega por faixa) e moedas sem curva de juros propria.
#include <cstdio>
#include <filesystem>

#include "qf/xasset/currency.hpp"
#include "qf/xasset/explain.hpp"
#include "qf/xasset/generic_mc_sample.hpp"
#include "qf/xasset/hjm_calibration.hpp"
#include "qf/xasset/hull_white_vol.hpp"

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
static const std::string FX = "USDBRL";
static GenericNettingSet one(std::vector<GenericTrade> t, bool margin = false) {
    GenericNettingSet n;
    n.id = "N", n.trades = std::move(t), n.hazard = StepCurve{{1, 2}, {0.03, 0.05, 0.06}};
    if (margin) n.csa = sample::csa(sample::CsaKind::Threshold, 0.0);  // threshold 0: sem a quina em que o bump oscila
    return n;
}
static double black(double F, double K, double sd, double P) {
    const double d = std::log(F / K) / sd + 0.5 * sd;
    return P * (F * aad::normal_cdf(d) - K * aad::normal_cdf(d - sd));
}
// todos os caminhos em que a vol do ativo entra: passo, quanto, opcao, reset, asiatica, strike flutuante, SOFR
static std::vector<GenericTrade> products() {
    std::vector<GenericTrade> t{foreign_vs_cdi("swap", "DI", FX, 0.05, 3.0, 1e6, 5.4e6, true), option_on("call", "DI", FX, 5.8, 2.5, 5e5, true),
                                fixed_vs_cdi("pre", "DI", 0.13, 3.0, 2e6, false), sofr_vs_cdi("sofr", "USD", FX, "3M", 0.01, 2.0, 4e5, 2.1e6, false)};
    GenericTrade reset;
    reset.id = "reset";
    GenericFlow f;
    f.curve = "DI", f.scalar = FX, f.t_pay = 2.5, f.t_fix = 2.0, f.t_reset = 1.0, f.amount = 1e6;
    reset.flows = {f};
    f = {}, f.curve = "DI", f.t_pay = 2.5, f.amount = -1.05e6;
    reset.flows.push_back(f);
    t.push_back(reset);
    auto days = [](int first, int last) {
        std::vector<AverageFixing> a;
        for (int d = first; d <= last; d += 3) a.push_back({d / 252.0, 1.0 / double((last - first) / 3 + 1), {}});
        return a;
    };
    for (int k = 0; k < 3; ++k) {  // NDF, opcao e strike flutuante asiaticos, com a media atravessando mudancas de faixa
        GenericTrade a;
        a.id = "asia" + std::to_string(k);
        f = {}, f.curve = "DI", f.scalar = FX, f.t_pay = 18 / 12.0, f.amount = 8e5, f.average = days(100, 370);
        if (k == 1) f.option = true, f.strike = 5.7;
        if (k == 2) f.option = f.floating_strike = true, f.t_fix = f.t_pay;
        a.flows = {f};
        t.push_back(a);
    }
    return t;
}
static double rel(double a, double b, double level) { return std::fabs(a - b) / std::max({std::fabs(b), 1e-3 * std::fabs(level), 1e-9}); }

int main(int argc, char** argv) try {
    const std::string data = argc > 1 ? argv[1] : "data";
    sample::Size z;
    z.years = 5.0;
    const GenericMarket flat = sample::market(z);
    const std::size_t X = flat.scalar(FX);
    GenericMarket m = flat;
    set_vol_term(m.scalars[X], {0.5, 1.0, 2.0}, {0.10, 0.22, 0.13, 0.19});
    GenericConfig c;
    c.n_paths = 400, c.event_nodes = true, c.vega = true;
    FundingCurves fund;

    {  // tres faixas com a mesma vol = vol constante
        GenericMarket s = flat;
        const double v = flat.scalars[X].vol;
        set_vol_term(s.scalars[X], {0.5, 1.0, 2.0}, {v, v, v, v});
        double w = 0.0;
        for (const auto mode : {SensMode::Hybrid, SensMode::FullTape}) {
            const GenericResult a = GenericEngine(flat, {one(products(), true)}, fund, c).run(mode), b = GenericEngine(s, {one(products(), true)}, fund, c).run(mode);
            w = std::max({w, rel(b.cva, a.cva, a.cva), rel(b.fva, a.fva, a.fva), rel(b.dcva.scalar[X], a.dcva.scalar[X], 1), rel(b.vcva.scalar[X], a.vcva.scalar[X], a.cva)});
        }
        check(w < 1e-9, fmt("faixas com a mesma vol dao o mesmo que vol constante, em 9 produtos: dif. %.0e", w));
    }
    {  // opcao hoje = Black com a media quadratica das faixas; e o forward continua martingal, com o quanto por faixa
        GenericConfig k;
        k.n_paths = 20000, k.pfe = false;
        for (std::size_t i = 0; i < k.n_paths; ++i) k.trace.push_back(i);
        GenericTrade bond;
        bond.id = "usd";
        GenericFlow f;
        f.curve = "DI", f.scalar = FX, f.t_pay = 4.0, f.amount = 1.0;
        bond.flows = {f};
        GenericNettingSet a = one({option_on("call", "DI", FX, 5.8, 2.5, 1.0, true)}), b = one({bond});
        b.id = "B";
        const GenericResult r = GenericEngine(m, {a, b}, {}, k).run();
        GenericConfig only = k;
        only.option_rate_vol = false;
        const auto &di = m.curves[m.curve("DI")].f0, &us = m.curves[m.curve("USD")].f0;
        double Pd = 0.0, Pf = 0.0;
        for (std::size_t j = 0; j < 30; ++j) Pd -= di[j] / 12, Pf -= us[j] / 12;
        const double var = 0.01 * 0.5 + 0.0484 * 0.5 + 0.0169 * 1.0 + 0.0361 * 0.5, S = m.scalars[X].S0;
        const double exact = black(S * std::exp(Pf - Pd), 5.8, std::sqrt(var), std::exp(Pd));
        const double alone = GenericEngine(m, {a}, {}, only).dump_path(0).mtm[0];
        check(std::fabs(alone / exact - 1.0) < 1e-12, fmt("sem a vol dos juros, opcao hoje = Black com a vol media: %.6f x %.6f", alone, exact));
        const double full = black(S * std::exp(Pf - Pd), 5.8, model_spot_vol(m, X, 2.5) * std::sqrt(2.5), std::exp(Pd));
        check(std::fabs(r.traces[0].mtm[0] / full - 1.0) < 1e-10 && full > exact, fmt("com ela, = Black com a vol implicita do modelo: %.6f x %.6f", r.traces[0].mtm[0], full));
        double worst = 0.0;
        for (std::size_t i : {6u, 18u, 30u, 42u}) {
            double s1 = 0.0, s2 = 0.0;
            const double n = double(k.n_paths) / 2;
            for (std::size_t p = 0; p < k.n_paths; p += 2) {
                auto v = [&](std::size_t q) { return r.traces[q].mtm[2 * i + 1] * std::exp(-r.traces[q].log_b[i]); };
                const double x = 0.5 * (v(p) + v(p + 1));
                s1 += x / n, s2 += x * x / n;
            }
            worst = std::max(worst, std::fabs(s1 - r.traces[0].mtm[1]) / std::sqrt((s2 - s1 * s1) / n));
        }
        check(worst < 4.0, fmt("valor descontado de 1 dolar em 4 anos e martingal em 4 datas: maior desvio %.1f erros padrao", worst));
    }
    for (const bool margin : {false, true}) {  // vega por faixa: hibrido = fita = bump
        const GenericEngine e(m, {one(products(), margin)}, fund, c);
        const GenericResult h = e.run(SensMode::Hybrid), t = e.run(SensMode::FullTape);
        double tape = 0.0, bump = 0.0, sum = 0.0;
        for (std::size_t b = 0; b < 4; ++b) {
            VolState d = e.zero_vols();
            d.sigma[X][b] = 1.0;
            const BumpResult u = bump_vol(e, d, 1e-6);
            tape = std::max({tape, rel(h.vcva.sigma[X][b], t.vcva.sigma[X][b], h.cva), rel(h.vfva.sigma[X][b], t.vfva.sigma[X][b], h.fva)});
            bump = std::max({bump, rel(h.vcva.sigma[X][b], u.dcva, h.cva), rel(h.vfva.sigma[X][b], u.dfva, h.fva)});
            sum += h.vcva.sigma[X][b] * m.scalars[X].vol_shape.values[b];
        }
        for (std::size_t q = 0; q < h.vcva.curve[1][0].size(); ++q) tape = std::max(tape, rel(h.vcva.curve[1][0][q], t.vcva.curve[1][0][q], h.cva));
        VolState d = e.zero_vols();
        d.scalar[X] = 1.0;
        const double level = bump_vol(e, d, 1e-6).dcva;
        const std::string w = margin ? " (com CSA)" : "";
        check(tape < 1e-9, "vega por faixa: hibrido = fita" + w + fmt(", dif. %.0e", tape));
        check(bump < 2e-4, "vega por faixa: hibrido = bump" + w + fmt(", dif. %.0e", bump));
        check(rel(sum, h.vcva.scalar[X], h.cva) < 1e-12 && rel(h.vcva.scalar[X], level, h.cva) < 2e-4, "e a vega do nivel e a soma das faixas" + w);
    }
    {  // cada produto sozinho, para um erro nao se esconder na soma
        double bump = 0.0;
        std::string who;
        for (const auto& p : products()) {
            const GenericEngine e(m, {one({p})}, fund, c);
            const GenericResult h = e.run(SensMode::Hybrid);
            for (std::size_t b = 0; b < 4; ++b) {
                VolState d = e.zero_vols();
                d.sigma[X][b] = 1.0;
                const BumpResult u = bump_vol(e, d, 1e-5);
                const double x = std::max(rel(h.vcva.sigma[X][b], u.dcva, h.cva), rel(h.vfva.sigma[X][b], u.dfva, h.cva));
                if (x > bump) bump = x, who = p.id;
            }
        }
        check(bump < 1e-3, "o mesmo com cada um dos 9 produtos sozinho: pior " + who + fmt(", dif. %.0e", bump));
    }
    {  // explain: a mudanca de uma faixa vira uma linha com a faixa certa
        Snapshot a;
        a.market = m;
        Snapshot b = a;
        set_vol_term(b.market.scalars[X], {0.5, 1.0, 2.0}, {0.10, 0.22, 0.14, 0.19});
        const auto mv = market_moves(a, b);
        bool ok = false;
        for (const auto& r : mv) ok = ok || (r.kind == "spot_vol" && r.bucket == 2 && std::fabs(r.move() - 1.0) < 1e-9);
        check(ok, "explain: +1 ponto na faixa de 1 a 2 anos aparece nela");
    }
    {
        auto bad = [&](StepCurve q) { return throws([&] { GenericMarket s = flat; s.scalars[X].vol_shape = q; GenericEngine(s, {one(products())}, fund, c); }, "Ativo USDBRL"); };
        check(bad({{0.51}, {1, 1}}) && bad({{1.0, 0.5}, {1, 1, 1}}) && bad({{1.0}, {1}}) && bad({{1.0}, {1, -1}}), "recusa faixa fora do mes, fora de ordem, sem valor ou negativa");
    }

    // ---- moedas sem curva ---------------------------------------------------------------
    const MarketText file = read_market(data + "/mercado_2026-12-23.txt");
    const GenericMarket& base = file.market;
    std::vector<CurrencyReport> rep;
    GenericMarket w = add_currencies(base, data + "/moedas_ilustrativo.csv", &rep);
    {
        // NDF no preco cotado vale zero hoje
        auto value = [&](const std::string& pair, double K, double T) {
            GenericConfig k;
            k.n_paths = 2, k.trace = {0};
            return GenericEngine(w, {one({forward_on("F", "DI", pair, K, T, T, 1.0)})}, {}, k).run().traces[0].mtm[0];
        };
        const double eur = std::max(std::fabs(value("EURBRL", 7.28, 1.0)), std::fabs(value("EURBRL", 8.00, 2.0)));
        // termo MXN por USD x termo do USDBRL: o par cruzado tem de fechar
        auto usd = [&](double T) {
            double y = 0.0;
            for (std::size_t j = 0; j < static_cast<std::size_t>(std::lround(12 * T)); ++j) y += (base.curves[base.curve("DI")].f0[j] - base.curves[base.curve("USD")].f0[j]) / 12;
            return base.scalars[base.scalar(FX)].S0 * std::exp(y);
        };
        const double mxn = std::max(std::fabs(value("MXNBRL", usd(1.0) / 19.10, 1.0)), std::fabs(value("MXNBRL", usd(5.0) / 22.00, 5.0)));
        check(eur < 1e-9 && mxn < 1e-9, fmt("os termos cotados sao reproduzidos: contra o real %.0e, contra o dolar %.0e", eur, mxn));
        const auto &clp = w.curves[w.curve("CLP")].f0, &us = w.curves[w.curve("USD")].f0;
        check(std::fabs(clp[40] - us[40] - 0.01) < 1e-15 && rep.size() == 3 && rep[2].source.find("PREMISSA") == 0, "sem termo: curva do dolar mais a premissa, e o relatorio diz que e premissa");
    }
    {  // martingal, e sensibilidade a curva implicita = bump: o risco do drift ja sai do motor
        GenericConfig k;
        k.n_paths = 4000;
        const GenericEngine e(w, {one({foreign_vs_cdi("S", "DI", "MXNBRL", 0.08, 5.0, 2e7, 2e7 * rep[1].S0, true)})}, fund, k);
        const GenericResult r = e.run(SensMode::Hybrid);
        const std::size_t cm = w.curve("MXN");
        double s = 0.0;
        for (double v : r.dcva.curve[cm]) s += v;
        auto cva = [&](double b) {
            GenericMarket q = w;
            for (double& v : q.curves[cm].f0) v += b;
            return GenericEngine(q, e.netting_sets(), fund, k).run().cva;
        };
        const double fd = (cva(1e-5) - cva(-1e-5)) / 2e-5;
        check(std::fabs(s / fd - 1.0) < 1e-3, fmt("CVA por +1 pp na taxa da moeda: %.0f pelo motor, %.0f por bump (CVA %.0f)", 0.01 * s, 0.01 * fd, r.cva));
        k.n_paths = 20000, k.pfe = false;
        for (std::size_t i = 0; i < k.n_paths; ++i) k.trace.push_back(i);
        GenericTrade bond;
        bond.id = "b";
        GenericFlow f;
        f.curve = "DI", f.scalar = "MXNBRL", f.t_pay = 5.0, f.amount = 1.0;
        bond.flows = {f};
        const GenericResult g = GenericEngine(w, {one({bond})}, {}, k).run();
        double s1 = 0.0, s2 = 0.0;
        for (std::size_t p = 0; p < k.n_paths; p += 2) {
            auto v = [&](std::size_t q) { return g.traces[q].mtm[48] * std::exp(-g.traces[q].log_b[48]); };
            const double x = 0.5 * (v(p) + v(p + 1));
            s1 += x / 1e4, s2 += x * x / 1e4;
        }
        const double dev = std::fabs(s1 - g.traces[0].mtm[0]) / std::sqrt((s2 - s1 * s1) / 1e4);
        check(dev < 4.0, fmt("1 peso em 5 anos, descontado, e martingal: desvio de %.1f erros padrao", dev));
    }
    {
        const GenericMarket h = hull_white_market(w, 2);
        const auto& v = h.curves[h.curve("MXN")].vol[0];
        check(std::all_of(v.begin(), v.end(), [](double x) { return x == 0.0; }) && h.curves[h.curve("DI")].vol.size() == 2, "a conversao para Hull-White pula a curva sem vol");
    }
    {  // vol cruzada: simulando as duas pernas
        const CrossVol x = cross_vol(0.16, 0.11, 0.3);
        check(std::fabs(x.vol - std::sqrt(0.0256 + 0.0121 - 2 * 0.3 * 0.0176)) < 1e-15 && std::fabs(x.corr(1.0, 0.3) - (0.16 - 0.3 * 0.11) / x.vol) < 1e-15, fmt("vol e correlacao do par cruzado a partir das duas pernas: %.2f%%", 100 * x.vol));
    }
    {  // arquivo de mercado com vol por prazo e moeda nova
        set_vol_term(w.scalars[w.scalar("MXNBRL")], {0.25, 1.0}, {0.12, 0.14, 0.15});
        const std::string p = (std::filesystem::temp_directory_path() / "xva_test_moedas.txt").string();
        write_market(p, file.date, w);
        const GenericMarket b = read_market(p).market;
        std::filesystem::remove(p);
        double g = 0.0;
        for (std::size_t s = 0; s < 3; ++s) g = std::max(g, std::fabs(b.scalars[b.scalar("MXNBRL")].sigma(s) - w.scalars[w.scalar("MXNBRL")].sigma(s)));
        for (std::size_t j = 0; j < 60; ++j) g = std::max(g, std::fabs(b.curves[b.curve("MXN")].f0[j] - w.curves[w.curve("MXN")].f0[j]));
        check(g < 1e-11 && b.scalars.size() == 5 && std::fabs(b.corr.rho("MXNBRL", FX) - 0.45) < 1e-12, "gravar e ler de volta o mercado com vol por prazo e moedas novas");
    }
    {
        auto add = [&](std::map<std::string, double> r, double vol = 0.1) { add_currency(base, {"JPYBRL", "JPY", 0.036, vol, r}, curve_over_usd(base, "USD", -0.03)); };
        check(throws([&] { add({{"USDBRL", 0.99}, {"DI#0", -0.9}}); }, "nao combinam") && throws([&] { add({{"XPTO", 0.5}}); }, "correlacao invalida") &&
              std::fabs(w.corr.rho("MXNBRL", "EURBRL") - 0.45 * 0.80) < 1e-12 &&
              throws([&] { add({}, 0.0); }, "vol positivos") && throws([&] { curve_from_forwards(base, "DI", 6.6, {{1.0, 7.0}, {1.0, 7.1}}); }, "prazo invalido"),
              "correlacao que falta passa pelo dolar; recusa correlacao impossivel, fator desconhecido, vol zero e termo repetido");
    }
    std::printf("\n%s\n", g_failures ? "HA FALHAS" : "tudo certo");
    return g_failures ? 1 : 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "erro: %s\n", e.what());
    return 1;
}
