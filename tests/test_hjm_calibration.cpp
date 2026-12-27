// Calibracao do Monte Carlo HJM (hjm_calibration.hpp): PCA contra a conta em Python, recuperacao de parametros
// conhecidos, formulas de vol contra o proprio motor, vega por cotacao contra bump com nova simulacao.
#include <cstdio>
#include <filesystem>

#include "qf/xasset/hjm_calibration.hpp"

using namespace qf::xa::gmc;
using qf::xa::History;
using qf::xa::ImpliedQuotes;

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
static double max_gap(const GenericMarket& a, const GenericMarket& b) {
    double g = 0.0;
    for (std::size_t c = 0; c < a.curves.size(); ++c)
        for (std::size_t k = 0; k < a.curves[c].vol.size(); ++k)
            for (std::size_t d = 0; d < a.curves[c].vol[k].size(); ++d) g = std::max(g, std::fabs(a.curves[c].vol[k][d] - b.curves[c].vol[k][d]));
    for (std::size_t x = 0; x < a.scalars.size(); ++x) for (std::size_t s = 0; s < a.scalars[x].vol_steps(); ++s) g = std::max(g, a.scalars[x].vol_steps() == b.scalars[x].vol_steps() ? std::fabs(a.scalars[x].sigma(s) - b.scalars[x].sigma(s)) : std::fabs(a.scalars[x].vol - b.scalars[x].vol));
    return g;
}
static double corr_gap(const GenericMarket& a, const GenericMarket& b) {
    double g = 0.0;
    for (const auto& [n, i] : a.corr.index())
        for (const auto& [q, j] : a.corr.index()) g = std::max(g, std::fabs(a.corr.rho(n, q) - b.corr.rho(n, q)));
    return g;
}
static double stdev(const std::vector<double>& v) {
    double m = 0.0, s = 0.0;
    for (double x : v) m += x / double(v.size());
    for (double x : v) s += (x - m) * (x - m);
    return std::sqrt(s / double(v.size() - 1));
}
static std::string iso(long days) {  // inverso de iso_to_days, por busca (so para o teste)
    int y = 1970 + int(days / 366);
    while (qf::xa::days_from_civil(y + 1, 1, 1) <= days) ++y;
    int m = 1;
    while (m < 12 && qf::xa::days_from_civil(y, m + 1, 1) <= days) ++m;
    char b[16];
    std::snprintf(b, sizeof b, "%04d-%02d-%02d", y, m, int(days - qf::xa::days_from_civil(y, m, 1)) + 1);
    return b;
}

int main(int argc, char** argv) try {
    const std::string data = argc > 1 ? argv[1] : "data";
    const MarketText file = read_market(data + "/mercado_2026-12-23.txt");
    const std::size_t M = file.market.curves[0].f0.size();
    const History hist = qf::xa::load_history(data + "/market_history.csv");
    HistoryOptions monthly;
    monthly.obs_per_year = 12.0;
    const HistoryFit hf = estimate_history(hist, brl_history(), M, monthly);
    const GenericMarket hm = with_history(file.market, hf);
    ImpliedQuotes q = qf::xa::load_implied_quotes(data + "/implied_vols_ilustrativo.csv");

    {  // tools/mercado_b3.py faz a mesma PCA em Python: duas implementacoes independentes
        double gv = 0.0, gc = 0.0;
        for (std::size_t c = 0; c < 3; ++c) {
            const auto &a = hm.curves[c], &b = file.market.curves[c];
            for (std::size_t k = 0; k < a.vol.size(); ++k)
                for (std::size_t d = 0; d < M; ++d)
                    gv = std::max(gv, std::fabs(a.vol[k][d] - b.vol[k][d]));
        }
        for (const auto& [n, i] : hm.corr.index())
            for (const auto& [r, j] : hm.corr.index())
                gc = std::max(gc, std::fabs(hm.corr.rho(n, r) - file.market.corr.rho(n, r)));
        check(gv < 1e-10 && gc < 5.1e-5, fmt("PCA e correlacoes iguais as do script Python: DI, USD e DAP dif. %.1e, correlacao %.1e (4 casas)", gv, gc));
    }
    {  // historia gerada com dois fatores e um cambio de parametros conhecidos: 200 anos mensais
        const std::vector<double> T{1, 2, 3, 4, 5};
        const double load[2][5] = {{0.012, 0.012, 0.012, 0.012, 0.012}, {0.008, 0.004, 0.0, -0.004, -0.008}}, fx = 0.15, r0 = 0.6, r1 = -0.3;
        qf::Xoshiro256 rng(7);
        History h;
        for (double t : T) h.columns.push_back("F_" + std::to_string(int(t)));
        h.columns.push_back("X");
        std::vector<double> row(6, 0.1);
        row[5] = 5.0;
        const std::size_t N = 2400;
        for (std::size_t i = 0; i <= N; ++i) {
            h.dates.push_back(iso(std::lround(double(i) * 365.25 / 12.0)));
            h.rows.push_back(row);
            const double z0 = qf::inverse_normal(rng.uniform()), z1 = qf::inverse_normal(rng.uniform()), z2 = qf::inverse_normal(rng.uniform());
            const double s = std::sqrt(1.0 / 12.0);
            for (std::size_t p = 0; p < 5; ++p) row[p] += s * (load[0][p] * z0 + load[1][p] * z1);
            row[5] *= std::exp(s * fx * (r0 * z0 + r1 * z1 + std::sqrt(1 - r0 * r0 - r1 * r1) * z2));
        }
        HistorySpec sp{{{"C", "F_", qf::xa::Compounding::Exp252, 2, 0.0, true}}, {{"X", "X"}}};
        const HistoryFit f = estimate_history(h, sp, 61);
        double e = 0.0;
        for (std::size_t d : {5u, 6u, 17u, 18u, 29u, 41u, 54u}) {  // entre os meios dos intervalos a vol e linear em d
            const double t = std::clamp((d + 0.5) / 12.0, 0.5, 4.5);
            e = std::max(e, std::fabs(f.vol[0][0][d] - 0.012)), e = std::max(e, std::fabs(std::fabs(f.vol[0][1][d]) - std::fabs(0.008 - 0.004 * (t - 0.5))));
        }
        const double sg = f.vol[0][1][5] > 0 ? 1.0 : -1.0, R0 = f.corr[2], R1 = sg * f.corr[5];
        check(e < 4e-4, fmt("PCA recupera os fatores que geraram a historia: erro maximo %.1f bp em 120", 1e4 * e));
        check(std::fabs(f.scalar_vol[0] - fx) < 4 * fx * f.vol_se() && std::fabs(R0 - r0) < 0.06 && std::fabs(R1 - r1) < 0.08,
              fmt("e a vol e as correlacoes do cambio: %.4f (0.15), %.3f (0.6), %.3f (-0.3)", f.scalar_vol[0], R0, R1));
        check(f.explained[0][0] + f.explained[0][1] > 1 - 1e-9 && throws([&] { sp.curves[0].factors = 3; estimate_history(h, sp, 61); }, "fatores nos dados"),
              "dois fatores explicam tudo, e pedir um terceiro e recusado");

        // vol dobra nos ultimos 10 anos: a meia-vida de 2 anos precisa enxergar
        History h2 = h;
        for (std::size_t i = N - 119; i <= N; ++i) h2.rows[i][5] = h2.rows[i - 1][5] * std::pow(h.rows[i][5] / h.rows[i - 1][5], 2.0);
        sp.curves[0].factors = 2;
        HistoryOptions ew;
        ew.half_life = 2.0;
        const HistoryFit g = estimate_history(h2, sp, 61, ew);
        ew.half_life = 0.0, ew.from = h2.dates[N - 120];
        const HistoryFit w = estimate_history(h2, sp, 61, ew);
        check(std::fabs(g.scalar_vol[0] / 0.30 - 1) < 4 * g.vol_se() && std::fabs(w.scalar_vol[0] / 0.30 - 1) < 4 * w.vol_se() && w.n_obs == 120,
              fmt("mudanca de regime: meia-vida de 2 anos da %.3f e janela de 10 anos %.3f (certo: 0.30)", g.scalar_vol[0], w.scalar_vol[0]));
    }
    {  // correlacao invalida (autovalor negativo) vira valida e muda pouco
        std::vector<double> c{1, 0.9, 0.2, 0.9, 1, 0.9, 0.2, 0.9, 1};
        const double fix = qf::xa::gmc::detail_cal_hjm::repair_correlation(c, 3);
        bool ok = true;
        try { qf::xa::cholesky(c, 3); } catch (const std::exception&) { ok = false; }
        check(ok && fix > 0.0 && fix < 0.25 && c[0] == 1.0 && c[1] == c[3], fmt("correlacao invalida corrigida: maior mudanca %.3f", fix));
    }

    const ImpliedFit x = calibrate_implied(hm, q);
    {
        double er = 0.0, es = 0.0;
        for (const auto& f : x.quotes) (f.rate ? er : es) = std::max(f.rate ? er : es, std::fabs(f.model / f.market - 1.0));
        check(er < 1e-9, fmt("as 5 opcoes de juros sao reproduzidas: maior erro relativo %.1e", er));
        double lo = 9.0, hi = 0.0;
        for (double v : x.levels[0].g) lo = std::min(lo, v), hi = std::max(hi, v);
        check(lo > 0.5 && hi < 2.5, fmt("sem ziguezague no nivel da vol: multiplicador entre %.2f e %.2f", lo, hi));
        check(es < 1e-9 && x.market.scalars[0].vol_steps() == 5, fmt("as 5 opcoes de cambio tambem, com vol por prazo: maior erro %.1e", es));
        const ImpliedFit one = calibrate_implied(hm, q, 2.0);
        double e2 = 1.0;
        for (const auto& f : one.quotes) if (!f.rate && f.expiry == 2.0) e2 = std::fabs(f.model / f.market - 1.0);
        check(e2 < 1e-9 && one.market.scalars[0].vol_steps() == 1, fmt("com o prazo de 2 anos escolhido, essa cotacao fecha: %.1e", e2));
        const auto &a = hm.curves[hm.curve("DI")], &b = x.market.curves[hm.curve("DI")];
        double g = 0.0;
        for (std::size_t d : {6u, 24u, 60u}) {
            const double g0 = b.vol[0][d] / a.vol[0][d];
            for (std::size_t k = 1; k < 3; ++k) g = std::max(g, std::fabs(b.vol[k][d] / a.vol[k][d] / g0 - 1.0));
        }
        check(g < 1e-12 && corr_gap(hm, x.market) == 0.0, "o nivel muda, a correlacao entre tenors e entre fatores nao");
        check(x.kept == std::vector<std::string>({"USD", "DAP", "IPCA"}), "quem nao tem cotacao fica com a vol historica, e e informado");
    }
    {  // mercado -> cotacoes do modelo -> calibracao a partir da historia: devolve o mesmo mercado
        GenericMarket t = hm;
        const auto di = t.curve("DI");
        for (auto& r : t.curves[di].vol) for (double& v : r) v *= 1.3;
        t.scalars[t.scalar("USDBRL")].vol = 0.19;
        ImpliedQuotes z;
        for (double e : {1.0, 3.0, 5.0}) for (double n : {1.0, 5.0}) z.rates.push_back({"DI", e, n, model_rate_vol(t, di, e, n)});
        for (double e : {0.5, 3.0, 5.0}) z.spots.push_back({"USDBRL", e, model_spot_vol(t, t.scalar("USDBRL"), e)});
        const ImpliedFit y = calibrate_implied(hm, z);
        check(max_gap(y.market, t) < 1e-9 && std::fabs(y.market.scalars[0].sigma(2) - 0.19) < 1e-9 && y.worst() < 1e-9, fmt("mais cotacoes que nos (6 opcoes sobre taxas de 1 e 5 anos): recupera o mercado, dif. %.1e", max_gap(y.market, t)));
    }
    {  // as formulas contra o proprio motor: vol dos cenarios simulados
        const auto& m = x.market;
        const double e = 3.0, n = 2.0;
        GenericNettingSet s;
        s.id = "N";
        GenericTrade bond, usd;
        bond.id = "B", usd.id = "U";
        GenericFlow f;
        f.curve = "DI", f.t_pay = e + n, f.amount = 1.0;
        bond.flows = {f};
        f.scalar = "USDBRL", f.t_pay = 5.0;
        usd.flows = {f};
        GenericNettingSet s2 = s;
        s2.id = "U", s.trades = {bond}, s2.trades = {usd};
        GenericConfig c;
        c.n_paths = 40000, c.antithetic = false, c.pfe = false;
        for (std::size_t i = 0; i < c.n_paths; ++i) c.trace.push_back(i);
        const GenericResult r = GenericEngine(m, {s, s2}, {}, c).run();
        std::vector<double> rate, fx;
        for (const auto& p : r.traces) {
            const auto i = static_cast<std::size_t>(std::lround(12 * e));
            rate.push_back(-std::log(p.mtm[i * 2]) / n);
            fx.push_back(std::log(p.spots[i]));
        }
        const double vr = stdev(rate) / std::sqrt(e), vx = stdev(fx) / std::sqrt(e), fr = model_rate_vol(m, m.curve("DI"), e, n), fs = model_spot_vol(m, m.scalar("USDBRL"), e);
        const double tol = 4.0 / std::sqrt(2.0 * double(c.n_paths));
        check(std::fabs(vr / fr - 1) < tol, fmt("opcao de 3 anos sobre a taxa de 2 anos: simulada %.1f bp, formula %.1f bp", 1e4 * vr, 1e4 * fr));
        check(std::fabs(vx / fs - 1) < tol, fmt("cambio em 3 anos: simulada %.3f%%, formula %.3f%% (so a vol do ativo, media: %.3f%%)", 100 * vx, 100 * fs, 100 * m.scalars[m.scalar("USDBRL")].vol));
    }
    {  // vega por cotacao (sem simular de novo) contra recalibrar e simular de novo, com os mesmos sorteios
        GenericNettingSet s;
        s.id = "N", s.hazard = flat_curve(0.03);
        s.trades = {fixed_vs_cdi("A", "DI", 0.14, 5.0, 1e7, true), foreign_vs_cdi("B", "DI", "USDBRL", 0.055, 4.0, 1e6, 5.6e6, true)};
        GenericConfig c;
        c.n_paths = 4000, c.vega = true, c.pfe = false;
        const GenericResult r = GenericEngine(x.market, {s}, {}, c).run(SensMode::Hybrid);
        const auto v = quote_vegas(hm, q, r.vcva);
        double worst = 0.0, big = 0.0;
        std::vector<double> fd;
        for (std::size_t i : {1u, 3u, 7u}) {
            auto cva = [&](double b) {
                auto z = q;
                (i < 5 ? z.rates[i].vol : z.spots[i - 5].vol) += b;
                auto cc = c;
                cc.vega = false;
                return GenericEngine(calibrate_implied(hm, z).market, {s}, {}, cc).run().cva;
            };
            const double b = i < 5 ? 1e-5 : 1e-4;
            fd.push_back((cva(b) - cva(-b)) / (2 * b));
            worst = std::max(worst, std::fabs(v[i] - fd.back())), big = std::max(big, std::fabs(fd.back()));
        }
        check(worst < 5e-3 * big, fmt("vega por cotacao = recalibrar e simular de novo: dif. relativa %.1e", worst / big));
    }
    {  // CIR: 400 anos mensais, simulados com 50 subpassos
        const double k = 0.5, th = 0.03, sg = 0.10, rho = 0.4, dt = 1.0 / 12.0;
        qf::Xoshiro256 rng(11);
        std::vector<double> y{th}, w;
        double v = th;
        for (int i = 0; i < 4800; ++i) {
            double sum = 0.0;
            for (int j = 0; j < 50; ++j) {
                const double a = qf::inverse_normal(rng.uniform()), b = qf::inverse_normal(rng.uniform());
                v = std::max(v + k * (th - v) * dt / 50 + sg * std::sqrt(v * dt / 50) * (rho * a + std::sqrt(1 - rho * rho) * b), 1e-8), sum += a;
            }
            y.push_back(v), w.push_back(sum);
        }
        const CirFit f = estimate_cir(y, dt, w);
        check(std::fabs(f.kappa - k) < 4 * f.kappa_se + 0.03 && std::fabs(f.theta - th) < 0.004 && std::fabs(f.sigma / sg - 1) < 0.06, fmt("CIR recuperado: kappa %.3f (0.5), theta %.4f (0.03), sigma %.4f (0.10)", f.kappa, f.theta, f.sigma));
        check(std::fabs(f.rho - rho) < 0.06, fmt("e a correlacao com o fator de juros: %.3f (0.4)", f.rho));
        check(throws([&] { auto z = y; z[3] = 0.0; estimate_cir(z, dt); }, "positiva"), "hazard zero e recusada");
    }
    {  // arquivo
        const std::string p = (std::filesystem::temp_directory_path() / "xva_test_calibracao.txt").string();
        write_market(p, file.date, x.market, {"teste"});
        const MarketText b = read_market(p);
        std::filesystem::remove(p);
        double g = 0.0;
        for (std::size_t c = 0; c < b.market.curves.size(); ++c) {
            const auto &u = b.market.curves[c].derived() ? b.market.curves[c].spread : b.market.curves[c].f0;
            const auto &t = x.market.curves[x.market.curve(b.market.curves[c].name)];
            const auto &w = t.derived() ? t.spread : t.f0;
            for (std::size_t j = 0; j < u.size(); ++j) g = std::max(g, std::fabs(u[j] - w[j]));
        }
        check(b.date == file.date && b.market.curves.size() == 4 && g < 1e-11 && max_gap(b.market, x.market) < 1e-11 && corr_gap(b.market, x.market) < 1e-11, "gravar e ler de volta o arquivo de mercado");
    }
    check(throws([&] { auto z = q; z.rates[0].factor = "SOFR"; calibrate_implied(hm, z); }, "derivada") &&
          throws([&] { auto z = q; z.rates[0].vol = 0.0; calibrate_implied(hm, z); }, "positiva") &&
          throws([&] { auto z = q; z.rates[0].expiry = 60.0; calibrate_implied(hm, z); }, "alem do ultimo tenor") &&
          throws([&] { auto z = q; z.spots = {{"USDBRL", 5.0, 0.01}}; calibrate_implied(hm, z); }, "menor que a que ja vem dos juros"),
          "recusa curva derivada, vol zero, prazo alem da curva e vol de cambio menor que a dos juros");
    std::printf("\n%s\n", g_failures ? "HA FALHAS" : "tudo certo");
    return g_failures ? 1 : 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "erro: %s\n", e.what());
    return 1;
}
