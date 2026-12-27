// Testes do Monte Carlo genérico dirigido por metadados (generic_mc.hpp).
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "qf/xasset/generic_mc.hpp"
#include "qf/xasset/generic_mc_sample.hpp"
#include "qf/xasset/xva.hpp"

using namespace qf::xa;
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

static GenericConfig config(std::size_t paths, bool anti = true, GridKind g = GridKind::Monthly) {
    GenericConfig c;
    c.n_paths = paths;
    c.antithetic = anti;
    c.grid = g;
    return c;
}

// maior |a - b| de cada bloco (curva, ou o vetor de spots) sobre o maior |b| do bloco
static double max_rel(const State& a, const State& b) {
    double worst = 0.0;
    auto block = [&](const std::vector<double>& x, const std::vector<double>& y) {
        double d = 0.0, m = 0.0;
        for (std::size_t i = 0; i < x.size(); ++i) {
            d = std::max(d, std::fabs(x[i] - y[i]));
            m = std::max(m, std::fabs(y[i]));
        }
        if (d > 0.0) worst = std::max(worst, m > 0.0 ? d / m : 1.0);
    };
    for (std::size_t c = 0; c < a.curve.size(); ++c) block(a.curve[c], b.curve[c]);
    block(a.scalar, b.scalar);
    return worst;
}

// Direções de bump: baldes isolados de cada curva, paralelo por curva, e cada spot
struct Dir {
    std::string name;
    State d;
    double eps;
};
static std::vector<Dir> directions(const GenericEngine& e, double eps_rate, double eps_rel) {
    std::vector<Dir> out;
    const auto& m = e.market();
    for (std::size_t c = 0; c < m.curves.size(); ++c) {
        if (!e.curve_active(c)) continue;
        for (std::size_t j : {std::size_t{0}, std::size_t{7}, e.active_buckets() - 1}) {
            State d = e.zero_state();
            d.curve[c][j] = 1.0;
            out.push_back({m.curves[c].name + "[" + std::to_string(j) + "]", d, eps_rate});
        }
        State d = e.zero_state();
        for (double& x : d.curve[c]) x = 1.0;
        out.push_back({m.curves[c].name + " paralelo", d, eps_rate});
    }
    for (std::size_t x = 0; x < m.scalars.size(); ++x) {
        if (!e.scalar_active(x)) continue;
        State d = e.zero_state();
        d.scalar[x] = m.scalars[x].S0;
        out.push_back({m.scalars[x].name, d, eps_rel});
    }
    return out;
}

// maior erro relativo do adjoint contra o bump
static double worst_vs_bump(const GenericEngine& e, const GenericResult& r, double eps_rate, double eps_rel) {
    double worst = 0.0;
    for (const auto& d : directions(e, eps_rate, eps_rel)) {
        const BumpResult b = bump(e, d.d, d.eps);
        const double ac = dot(r.dcva, d.d), af = dot(r.dfva, d.d);
        worst = std::max(worst, std::fabs(ac - b.dcva) / std::max(std::fabs(b.dcva), 1e-3 * std::fabs(r.cva)));
        worst = std::max(worst, std::fabs(af - b.dfva) / std::max(std::fabs(b.dfva), 1e-3 * std::fabs(r.fva)));
    }
    return worst;
}

static GenericMarket flat_market(double r, double q, double vol) {  // juros determinísticos
    GenericMarket m;
    m.numeraire = "D";
    for (auto [n, v] : {std::pair<const char*, double>{"D", r}, {"F", q}}) {
        CurveRiskFactors c;
        c.name = n;
        c.f0.assign(24, v);
        c.vol = {std::vector<double>(24, 0.0)};
        m.curves.push_back(c);
    }
    m.scalars.push_back({"X", 100.0, vol, RateDifferential("D", "F")});
    m.corr = CorrelationData({"D#0", "F#0", "X"}, {1, 0, 0, 0, 1, 0, 0, 0, 1});
    return m;
}

// ---- vega ---------------------------------------------------------------------------
using Grad4 = State GenericResult::*;
using Vega4 = VolState GenericResult::*;
static const Grad4 kDeltas[] = {&GenericResult::dcva, &GenericResult::ddva, &GenericResult::dfva, &GenericResult::dcolva};
static const Vega4 kVegas[] = {&GenericResult::vcva, &GenericResult::vdva, &GenericResult::vfva, &GenericResult::vcolva};

static double max_rel(const VolState& a, const VolState& b) {
    double worst = 0.0;
    auto block = [&](const std::vector<double>& x, const std::vector<double>& y) {
        double d = 0.0, m = 0.0;
        for (std::size_t i = 0; i < x.size(); ++i)
            d = std::max(d, std::fabs(x[i] - y[i])), m = std::max(m, std::fabs(y[i]));
        if (d > 0.0) worst = std::max(worst, m > 0.0 ? d / m : 1.0);
    };
    if (a.curve.size() != b.curve.size() || a.curve.empty()) return 1.0;
    for (std::size_t c = 0; c < a.curve.size(); ++c) {
        std::vector<double> x, y;  // a curva inteira é um bloco: um fator PCA pode ser quase nulo
        for (const auto& row : a.curve[c]) x.insert(x.end(), row.begin(), row.end());
        for (const auto& row : b.curve[c]) y.insert(y.end(), row.begin(), row.end());
        block(x, y);
    }
    block(a.scalar, b.scalar);
    return worst;
}

// Curva inteira em escala, fator PCA isolado em escala, baldes (k, d) isolados, e a vol de cada ativo
struct VolDir {
    std::string name;
    VolState d;
    double eps;
};
static std::vector<VolDir> vol_directions(const GenericEngine& e, double eps) {
    std::vector<VolDir> out;
    const auto& m = e.market();
    for (std::size_t c = 0; c < m.curves.size(); ++c) {
        if (!e.curve_active(c) || m.curves[c].derived()) continue;
        VolState all = e.zero_vols();
        all.curve[c] = m.curves[c].vol;
        out.push_back({m.curves[c].name + " x (1+eps)", all, eps});
        for (std::size_t k = 0; k < m.curves[c].vol.size(); ++k) {
            VolState d = e.zero_vols();
            d.curve[c][k] = m.curves[c].vol[k];
            out.push_back({m.curves[c].factor_name(k), d, eps});
        }
        for (std::size_t j : {std::size_t{1}, std::size_t{7}, e.active_buckets() - 1}) {
            VolState d = e.zero_vols();
            d.curve[c][0][j] = 0.01;
            out.push_back({m.curves[c].name + "[0][" + std::to_string(j) + "]", d, eps});
        }
    }
    for (std::size_t x = 0; x < m.scalars.size(); ++x) {
        VolState d = e.zero_vols();
        d.scalar[x] = 0.2;
        out.push_back({m.scalars[x].name, d, eps});
    }
    return out;
}
// Maior erro nas 4 medidas, relativo ao bump (ou a 0,1% da medida, quando a vega é desprezível)
static double worst_vega(const GenericEngine& e, const GenericResult& h, double eps, std::string* where = nullptr) {
    double worst = 0.0;
    for (const auto& d : vol_directions(e, eps)) {
        const BumpResult b = bump_vol(e, d.d, d.eps);
        const double num[] = {b.dcva, b.ddva, b.dfva, b.dcolva}, lvl[] = {h.cva, h.dva, h.fva, h.colva};
        for (int m = 0; m < 4; ++m) {
            const double err = std::fabs(dot(h.*kVegas[m], d.d) - num[m]) /
                               std::max({std::fabs(num[m]), 1e-3 * std::fabs(lvl[m]), 1e-6});
            if (err > worst) {
                worst = err;
                if (where) *where = d.name + " m" + std::to_string(m);
            }
        }
    }
    return worst;
}
static GenericConfig four_measures(GenericConfig c) {  // DVA, FVA com CSA e ColVA ligados, e a vega
    c.own.hazard = flat_curve(0.015);
    c.funding_collateral = FundingCollateral::FromCsa;
    c.col_spread_rec = flat_curve(0.0010);
    c.col_spread_post = flat_curve(0.0005);
    c.vega = true;
    return c;
}
// mu[d] = h/2 (|S_d|^2 - |S_{d-1}|^2) - quanto, refeito aqui para usar como drift fornecido
static std::vector<double> hjm_drift(const GenericMarket& m, std::size_t c, const std::string& fx) {
    const auto& cv = m.curves[c];
    const std::size_t K = cv.vol.size(), M = cv.f0.size();
    std::vector<double> mu(M, 0.0), S(K, 0.0);
    double prev = 0.0;
    for (std::size_t d = 1; d < M; ++d) {
        double q = 0.0, quad = 0.0;
        for (std::size_t k = 0; k < K; ++k) {
            S[k] += cv.vol[k][d];
            if (!fx.empty()) q += m.corr.rho(cv.factor_name(k), fx) * m.scalars[m.scalar(fx)].vol * cv.vol[k][d];
        }
        for (std::size_t a = 0; a < K; ++a)
            for (std::size_t b = 0; b < K; ++b) quad += S[a] * S[b] * m.corr.rho(cv.factor_name(a), cv.factor_name(b));
        mu[d] = 0.5 * cv.h * (quad - prev) - q;
        prev = quad;
    }
    return mu;
}

static int vega_tests() {
    sample::Size z;
    z.years = 4.0;
    const GenericMarket mkt = sample::market(z);
    const FundingCurves fund;

    // ---- V1. fórmula fechada de Black ------------------------------------------------------
    std::printf("Vega: oraculo de Black (juros deterministicos):\n");
    for (bool option : {false, true}) {
        GenericNettingSet ns;
        ns.id = "N";
        ns.trades = {option ? option_on("o", "D", "X", 105.0, 2.0, 1.0, true) : forward_on("f", "D", "X", 105.0, 2.0, 2.0, 1.0)};
        auto cfg = config(100000);
        cfg.vega = true;
        cfg.pfe = false;
        GenericEngine e(flat_market(0.10, 0.03, 0.25), {ns}, fund, cfg);
        const auto r = e.run(SensMode::Hybrid);
        // Forward: EPE(t) é uma call de prazo t. Opção comprada: EPE(t) = prêmio, para todo t.
        const double F = 100.0 * std::exp(0.07 * 2.0), D = std::exp(-0.10 * 2.0);
        GenericResult an = r;
        for (std::size_t i = 0; i < r.sets[0].epe.size(); ++i) {
            const double T = option ? 2.0 : r.t[i], sd = 0.25 * std::sqrt(T);
            const double d1 = sd > 0.0 ? std::log(F / 105.0) / sd + 0.5 * sd : 0.0;
            const double v = D * F * std::exp(-0.5 * d1 * d1) * 0.3989422804014327 * std::sqrt(T);
            an.sets[0].epe[i] = an.funding[0].epe[i] = v;
            an.sets[0].ene[i] = an.funding[0].ene[i] = option ? 0.0 : v;  // paridade: put e call têm a mesma vega
        }
        const auto x = integrate(an, e.xva_curves());
        const double ec = r.vcva.scalar[0] / x.total.cva - 1.0, ef = r.vfva.scalar[0] - x.total.fva();
        check(std::fabs(ec) < 0.015 && std::fabs(ef) < 0.015 * x.total.fca,
              std::string(option ? "opcao comprada" : "forward") +
                  fmt(": vega de CVA %.5f x %.5f (Black)", r.vcva.scalar[0], x.total.cva) +
                  fmt("; de FVA %.5f x %.5f", r.vfva.scalar[0], x.total.fva()));
    }

    // ---- V2. híbrido x fita x bump -----------------------------------------------------------
    std::printf("\nVega: hibrido x fita completa x bump (CVA, DVA, FVA e ColVA):\n");
    struct Case {
        const char* name;
        sample::CsaKind kind;
        GridKind grid;
        bool reuse;
        FundingScope scope;
        std::size_t paths;
    };
    const Case cases[] = {
        {"sem CSA, mensal", sample::CsaKind::None, GridKind::Monthly, true, FundingScope::NettingSet, 512},
        {"threshold com reuso, mensal", sample::CsaKind::Threshold, GridKind::Monthly, true, FundingScope::Portfolio, 512},
        {"threshold sem reuso, mensal", sample::CsaKind::Threshold, GridKind::Monthly, false, FundingScope::NettingSet, 512},
        {"threshold sem reuso, diaria", sample::CsaKind::Threshold, GridKind::Daily, false, FundingScope::NettingSet, 32},
    };
    for (const auto& c : cases) {
        sample::Size zc = z;
        const bool daily = c.grid == GridKind::Daily;
        if (daily) zc.years = 2.0;
        auto cfg = four_measures(config(c.paths, true, c.grid));
        cfg.funding = c.scope;
        auto sets = sample::portfolio(zc, c.kind);
        for (auto& s : sets) {
            if (s.csa) s.csa->rehypothecation = c.reuse;
            for (auto& t : s.trades)
                if (t.csa) t.csa->rehypothecation = c.reuse;
        }
        GenericEngine e(sample::market(zc), sets, fund, cfg);
        const auto h = e.run(SensMode::Hybrid), t = e.run(SensMode::FullTape);
        double hv = 0.0, hd = 0.0;
        for (int m = 0; m < 4; ++m) hv = std::max(hv, max_rel(h.*kVegas[m], t.*kVegas[m])), hd = std::max(hd, max_rel(h.*kDeltas[m], t.*kDeltas[m]));
        check(hv < 1e-10 && hd < 1e-10, std::string(c.name) + fmt(": hibrido = fita, vega %.1e e delta %.1e", hv, hd));
        std::string where;
        const double hb = worst_vega(e, h, 1e-5, &where);
        check(hb < 1e-4, std::string(c.name) + fmt(": hibrido = bump (erro max %.1e, em ", hb) + where + ")");

        // ligar a vega não muda preço nem delta; desligada, não devolve nada
        cfg.vega = false;
        GenericEngine off(sample::market(zc), sets, fund, cfg);
        const auto o = off.run(SensMode::Hybrid);
        double dd = 0.0;
        for (int m = 0; m < 4; ++m) dd = std::max(dd, max_rel(o.*kDeltas[m], h.*kDeltas[m]));
        check(o.cva == h.cva && o.dva == h.dva && o.fva == h.fva && o.colva == h.colva && dd < 1e-11 && o.vcva.curve.empty(),
              std::string(c.name) + fmt(": com e sem vega, XVA identico e mesmo delta (%.1e)", dd));
        if (!daily && c.reuse && c.kind == sample::CsaKind::Threshold) {
            cfg.vega = true;
            cfg.n_threads = 1;
            const auto one = GenericEngine(sample::market(zc), sets, fund, cfg).run(SensMode::Hybrid);
            check(max_rel(one.vcva, h.vcva) == 0.0 && max_rel(one.vfva, h.vfva) == 0.0, "vega bit a bit igual com 1 e com N threads");
            const auto fv = factor_vega(h.vcva, e.vols());
            VolState d = e.zero_vols();
            d.curve[0][1] = e.market().curves[0].vol[1];
            check(std::fabs(fv[0][1] / dot(h.vcva, d) - 1.0) < 1e-14, "factor_vega() = soma em d de dCVA/ds[k][d] s[k][d]");
        }
    }

    // ---- V3. quanto ----------------------------------------------------------------------------
    std::printf("\nVega do cambio e o quanto:\n");
    {
        // Um título em USD, sem conversão: o câmbio não aparece no preço, só no drift quanto da curva
        GenericNettingSet ns;
        ns.id = "N";
        GenericTrade t;
        t.id = "q";
        t.flows.push_back({"USD", 3.0, 1e6, "", {}, {}});
        ns.trades = {t};
        auto cfg = four_measures(config(2048));
        const std::size_t us = mkt.curve("USD"), fx = mkt.scalar("USDBRL");
        const double rho = mkt.corr.rho("USD#0", "USDBRL");
        GenericEngine e(mkt, {ns}, fund, cfg);
        const auto h = e.run(SensMode::Hybrid), tp = e.run(SensMode::FullTape);
        VolState d = e.zero_vols();
        d.scalar[fx] = 1.0;
        const double b = bump_vol(e, d, 1e-5).dcva, v = h.vcva.scalar[fx];
        check(rho != 0.0 && v != 0.0 && std::fabs(v / b - 1.0) < 1e-6 && std::fabs(v / tp.vcva.scalar[fx] - 1.0) < 1e-10,
              fmt("titulo em USD, rho = %.2f: dCVA/dvol_fx = %.4f = fita = bump (%.4f), so pelo quanto", rho, v, b));
        auto m0 = mkt;  // sem correlação não há quanto
        {
            const std::size_t n = m0.corr.size();
            std::vector<std::string> names(n);
            for (const auto& [s, i] : m0.corr.index()) names[i] = s;
            std::vector<double> R(n * n);
            for (std::size_t i = 0; i < n; ++i)
                for (std::size_t j = 0; j < n; ++j) R[i * n + j] = i != j && (names[i] == "USDBRL" || names[j] == "USDBRL") ? 0.0 : m0.corr.rho(names[i], names[j]);
            m0.corr = CorrelationData(names, R);
        }
        check(GenericEngine(m0, {ns}, fund, cfg).run(SensMode::Hybrid).vcva.scalar[fx] == 0.0, "com rho = 0 a mesma vega e zero");

        // Swap cambial, com o drift da curva USD fornecido: some só o pedaço do quanto
        ns.trades = {foreign_vs_cdi("s", "DI", "USDBRL", 0.04, 3.0, 2e5, 1e6, true)};
        auto mp = mkt;
        mp.curves[us].drift = CurveDrift::Provided;
        mp.curves[us].mu = hjm_drift(mkt, us, "USDBRL");
        GenericEngine full(mkt, {ns}, fund, cfg), prov(mp, {ns}, fund, cfg);
        const auto hf = full.run(SensMode::Hybrid), hp = prov.run(SensMode::Hybrid), tf = prov.run(SensMode::FullTape);
        check(std::fabs(hf.cva / hp.cva - 1.0) < 1e-12 && std::fabs(hf.vcva.scalar[fx] / hp.vcva.scalar[fx] - 1.0) > 1e-4,
              fmt("swap cambial: vega de cambio %.1f com quanto, %.1f com o drift de USD fornecido (mesmo CVA)",
                  hf.vcva.scalar[fx], hp.vcva.scalar[fx]));
        double hv = 0.0;
        for (int m = 0; m < 4; ++m) hv = std::max(hv, max_rel(hp.*kVegas[m], tf.*kVegas[m]));
        const double e1 = worst_vega(full, hf, 1e-5), e2 = worst_vega(prov, hp, 1e-5);
        check(hv < 1e-10 && e1 < 1e-4 && e2 < 1e-4, fmt("hibrido = bump com quanto (%.1e) e sem (%.1e); = fita (%.1e)", e1, e2, hv));
    }

    // ---- V4. drift fornecido -------------------------------------------------------------------
    std::printf("\nCurveDrift::Provided:\n");
    {
        GenericNettingSet ns;
        ns.id = "N";
        ns.trades = {fixed_vs_cdi("a", "DI", 0.14, 3.0, 1e6, true)};
        auto mp = mkt;
        mp.curves[0].drift = CurveDrift::Provided;
        mp.curves[0].mu = hjm_drift(mkt, 0, "");
        const auto cfg = four_measures(config(2048));
        GenericEngine a(mkt, {ns}, fund, cfg), p(mp, {ns}, fund, cfg);
        const auto ra = a.run(SensMode::Hybrid), rp = p.run(SensMode::Hybrid), tp = p.run(SensMode::FullTape);
        double hv = 0.0;
        for (int m = 0; m < 4; ++m) hv = std::max(hv, max_rel(rp.*kVegas[m], tp.*kVegas[m]));
        const double hb = worst_vega(p, rp, 1e-5), gap = max_rel(ra.vcva, rp.vcva);
        check(std::fabs(ra.cva / rp.cva - 1.0) < 1e-12 && hv < 1e-10 && hb < 1e-4 && gap > 1e-4,
              fmt("mesmo CVA; o termo de mu some da vega (dif. %.1e); hibrido = fita (%.1e) = bump (%.1e)", gap, hv, hb));
    }

    // ---- V5. curva derivada --------------------------------------------------------------------
    std::printf("\nCurva derivada (NTNB = DI + spread):\n");
    {
        GenericNettingSet ns;
        ns.id = "N";
        GenericTrade t;
        t.id = "z";
        t.flows.push_back({"NTNB", 3.0, 1e6, "", {}, {}});
        ns.trades = {t, fixed_vs_cdi("b", "NTNB", 0.13, 2.0, 1e6, false)};
        GenericEngine e(mkt, {ns}, fund, four_measures(config(2048)));
        const auto h = e.run(SensMode::Hybrid);
        const double hb = worst_vega(e, h, 1e-5);
        check(hb < 1e-4 && h.vcva.curve[mkt.curve("NTNB")].empty(), fmt("a vega vai toda para a curva-base = bump (erro max %.1e)", hb));
    }

    // ---- V6. MTA -------------------------------------------------------------------------------
    // Como no delta: a derivada pathwise não vê os saltos do MTA. Referência: bump da regra exata,
    // com bump grande (5% da vol) e erro padrão sobre sementes.
    std::printf("\nVega com MTA:\n");
    for (double mta : {2e5, 5e5}) {
        GenericNettingSet ns;
        ns.id = "N";
        ns.trades = {fixed_vs_cdi("a", "DI", 0.145, 3.0, 1e7, true)};
        Csa c;
        c.threshold_cpty = c.threshold_own = 5e4;
        c.mta_cpty = c.mta_own = mta;
        ns.csa = c;
        const int seeds = 12;
        double exact = 0, smooth = 0, ref = 0, diff = 0, diff2 = 0, hv = 0.0;
        for (int k = 0; k < seeds; ++k) {
            auto cfg = config(8000);
            cfg.seed = 700 + static_cast<std::uint64_t>(k);
            cfg.pfe = false;
            cfg.vega = true;
            GenericEngine e0(mkt, {ns}, fund, cfg);
            cfg.mta_smooth = 0.10;
            GenericEngine e1(mkt, {ns}, fund, cfg);
            VolState d = e0.zero_vols();
            d.curve[0] = mkt.curves[0].vol;
            const double b = bump_vol(e0, d, 0.05).dcva;
            const double s = dot(e1.run(SensMode::Hybrid).vcva, d);
            exact += dot(e0.run(SensMode::Hybrid).vcva, d) / seeds;
            smooth += s / seeds, ref += b / seeds, diff += (s - b) / seeds, diff2 += (s - b) * (s - b) / seeds;
            if (k == 0)
                for (MtaMethod m : {MtaMethod::Boundary, MtaMethod::Trigger}) {
                    cfg.n_paths = 512, cfg.mta_method = m;
                    GenericEngine es(mkt, {ns}, fund, cfg);
                    hv = std::max(hv, max_rel(es.run(SensMode::Hybrid).vcva, es.run(SensMode::FullTape).vcva));
                }
        }
        const double se = std::sqrt((diff2 - diff * diff) / (seeds - 1));
        check(std::fabs(diff) < 4.0 * se && std::fabs(diff) < 0.35 * std::fabs(exact - ref),
              fmt("MTA %.0f mil: vega da curva com w = 10%% %.0f, sem %.0f", mta / 1e3, smooth, exact) +
                  fmt(", bump %.0f (dif. %.0f +- %.0f)", ref, diff, se));
        check(hv < 1e-9, fmt("   hibrido = fita, Boundary e Trigger (%.1e)", hv));
    }

    std::printf("\n%s (%d falhas)\n", g_failures ? "FALHOU" : "TUDO OK", g_failures);
    return g_failures ? 1 : 0;
}

static int base_tests() {
    sample::Size z;
    z.years = 4.0;
    const GenericMarket mkt = sample::market(z);
    const FundingCurves fund;

    // ---- 1. martingal -------------------------------------------------------------
    std::printf("Martingal (inclusive curva estrangeira com quanto):\n");
    for (GridKind g : {GridKind::Monthly, GridKind::Daily})
        for (bool anti : {false, true}) {
            const std::size_t n = g == GridKind::Daily ? 2000 : 20000;
            GenericEngine e(mkt, sample::portfolio(z, sample::CsaKind::None), fund, config(n, anti, g));
            // E[1/B(t)], E[P(t,T)/B(t)] e E[S(t) P_usd(t,T)/B(t)] = S0 P_usd(0,T), t = 2 e T = 4 anos
            const std::size_t pairs = anti ? n / 2 : n;
            const int T = 4 * kDaysPerYear;
            double s1[3]{}, s2[3]{}, ref[3]{};
            for (std::size_t p = 0; p < pairs; ++p) {
                double v[3]{};
                for (std::size_t q = 0; q < n / pairs; ++q)
                    e.observe_scenario(p * (n / pairs) + q, [&](const GenericEngine::MarketView& m) {
                        if (p == 0 && q == 0 && m.node == 0) {
                            ref[0] = m.bond(0, T / 2);
                            ref[1] = m.bond(0, T);
                            ref[2] = m.spot(0) * m.bond(1, T);
                        }
                        if (std::fabs(e.node_time(m.node) - 2.0) > 1e-12) return;
                        const double D = std::exp(-m.log_b);
                        v[0] += D;
                        v[1] += D * m.bond(0, T);
                        v[2] += D * m.spot(0) * m.bond(1, T);
                    });
                for (int k = 0; k < 3; ++k) {
                    v[k] /= static_cast<double>(n / pairs);
                    s1[k] += v[k];
                    s2[k] += v[k] * v[k];
                }
            }
            double worst = 0.0;
            for (int k = 0; k < 3; ++k) {
                const double mean = s1[k] / pairs, se = std::sqrt((s2[k] / pairs - mean * mean) / pairs);
                worst = std::max(worst, std::fabs(mean - ref[k]) / se);
            }
            check(worst < 3.5, std::string(g == GridKind::Daily ? "diaria" : "mensal") + (anti ? ", antithetic" : ", simples") +
                                   fmt(": 1/B, P/B e S P_usd/B a no maximo %.2f erros padrao", worst));
        }

    // ---- 2. fórmula fechada ----------------------------------------------------------
    std::printf("\nOraculos independentes:\n");
    {
        GenericNettingSet ns;
        ns.id = "N";
        ns.trades = {forward_on("fwd", "D", "X", 105.0, 2.0, 2.0, 1.0)};
        GenericEngine e(flat_market(0.10, 0.03, 0.25), {ns}, fund, config(200000));
        const auto r = e.run();
        double worst = 0.0;
        const double F = 100.0 * std::exp(0.07 * 2.0), D = std::exp(-0.10 * 2.0);
        for (std::size_t k = 1; k < 24; ++k) {
            const double sd = 0.25 * std::sqrt(r.t[k]), d1 = std::log(F / 105.0) / sd + 0.5 * sd;
            const double bs = D * (F * aad::normal_cdf(d1) - 105.0 * aad::normal_cdf(d1 - sd));
            worst = std::max(worst, std::fabs(r.sets[0].epe[k] / bs - 1.0));
        }
        check(worst < 0.01, fmt("EPE de um forward = Black-Scholes em todas as datas (erro max %.2f%%)", 100 * worst));
        // PFE: quantil da lognormal
        const double t = r.t_pfe[12], S = 100.0 * std::exp((0.07 - 0.5 * 0.0625) * t + 0.25 * std::sqrt(t) * 1.959964);
        const double q = S * std::exp(-0.03 * (2.0 - t)) - 105.0 * std::exp(-0.10 * (2.0 - t));
        check(std::fabs(r.sets[0].pfe[12] / q - 1.0) < 0.015, fmt("PFE 97,5%% em 1 ano: %.3f x %.3f (fechada)", r.sets[0].pfe[12], q));
    }
    {
        // CSA com threshold, MTA, rounding e IA: o motor contra a regra de netting.hpp aplicada ao MtM do caminho
        GenericNettingSet ns;
        ns.id = "N";
        ns.trades = {fixed_vs_cdi("a", "DI", 0.14, 1.5, 1e6, true)};
        Csa c;
        c.threshold_cpty = 5e3, c.threshold_own = 8e3, c.mta_cpty = 2e3, c.mta_own = 1e3;
        c.rounding = 500, c.independent_amount = 1e3, c.margin_frequency_days = 5;
        ns.csa = c;
        GenericEngine e(mkt, {ns}, fund, config(64, true, GridKind::Daily));
        bool same = true, told = true;
        std::size_t moved = 0, blocked = 0;
        for (std::size_t s = 0; s < 64; ++s) {
            const PathDump d = e.dump_path(s);
            double held = c.required(d.mtm[0]);
            for (std::size_t i = 0; i < d.mtm.size(); ++i) {
                const MarginCall& m = d.margin[i];
                MarginStatus want = i < 10 ? MarginStatus::BeforeMpor : MarginStatus::OffSchedule;
                told = told && m.before == held;
                if (i >= 10 && (i - 10) % 5 == 0) {
                    const double h = c.call(held, d.mtm[i - 10]);
                    const double delta = c.required(d.mtm[i - 10]) - held;
                    want = delta == 0.0 ? MarginStatus::Unchanged
                           : std::fabs(delta) < (delta > 0 ? c.mta_cpty : c.mta_own) ? MarginStatus::BlockedByMta
                                                                                     : MarginStatus::Called;
                    blocked += want == MarginStatus::BlockedByMta;
                    moved += h != held;
                    held = h;
                }
                same = same && std::fabs(d.exposure[i] - (d.mtm[i] - held)) < 1e-6;
                told = told && m.status == want && m.after == held && std::fabs(d.t[i] - static_cast<double>(i) / kDaysPerYear) < 1e-12;
            }
        }
        check(same && moved > 100, fmt("CSA diario (MPOR 10, margem semanal) = Csa::call de netting.hpp; %.0f chamadas", double(moved)));
        check(told && blocked > 100, fmt("dump_path explica cada data: chamada feita, travada pelo MTA (%.0f), fora do calendario", double(blocked)));
        check(e.ring_rows() == 11, "janela circular do MPOR: 11 linhas, nao 378 datas");
    }

    // ---- 3. submatriz ativa -------------------------------------------------------
    std::printf("\nCorrelacao, reprodutibilidade e threads:\n");
    {
        std::vector<GenericNettingSet> ns(1);
        ns[0].id = "N";
        ns[0].trades = {fixed_vs_cdi("a", "DI", 0.14, 4.0, 1e6, true), forward_on("b", "DI", "CO2", 70, 3.0, 3.0, 1e4)};
        auto cfg = config(512);
        GenericEngine a(mkt, ns, fund, cfg);
        cfg.full_correlation = true;
        GenericEngine b(mkt, ns, fund, cfg);
        const auto& na = a.factor_names();
        const std::size_t n = na.size();
        double err = 0.0;
        for (std::size_t i = 0; i < n; ++i)
            for (std::size_t j = 0; j < n; ++j) {
                double s = 0.0;
                for (std::size_t k = 0; k < n; ++k) s += a.cholesky_factor()[i * n + k] * a.cholesky_factor()[j * n + k];
                err = std::max(err, std::fabs(s - mkt.corr.rho(na[i], na[j])));
            }
        check(n == 4 && b.factor_names().size() == 9 && err < 1e-15,
              fmt("submatriz de %.0f dos %.0f fatores: L L' = correlacao original (erro %.0e)", double(n),
                  double(b.factor_names().size()), err));
        const auto ra = a.run(SensMode::Hybrid), rb = b.run(SensMode::Hybrid);
        check(ra.cva == rb.cva && ra.fva == rb.fva && max_rel(ra.dcva, rb.dcva) == 0.0,
              "submatriz ativa e matriz cheia: mesmos caminhos, XVA e deltas bit a bit");
    }
    // ---- 4. reprodutibilidade --------------------------------------------------------
    {
        auto cfg = config(640);
        cfg.trace = {0, 1, 333, 639};
        cfg.n_threads = 1;
        const auto ns = sample::portfolio(z, sample::CsaKind::Mta);
        GenericEngine e1(mkt, ns, fund, cfg);
        cfg.n_threads = 7;
        GenericEngine e7(mkt, ns, fund, cfg);
        const auto r1 = e1.run(SensMode::Hybrid), r7 = e7.run(SensMode::Hybrid);
        bool same = true;
        for (std::size_t k = 0; k < cfg.trace.size(); ++k) {
            const PathDump d = e1.dump_path(cfg.trace[k]);
            same = same && d == r1.traces[k] && d == r7.traces[k];
        }
        check(same, "dump_path = mesmo caminho dentro do lote, com 1 e com 7 threads (bit a bit)");
        const auto t1 = e1.run(SensMode::FullTape), t7 = e7.run(SensMode::FullTape);
        check(r1.cva == r7.cva && r1.fva == r7.fva && r1.sets[0].pfe == r7.sets[0].pfe &&
                  max_rel(r1.dcva, r7.dcva) == 0.0 && max_rel(t1.dcva, t7.dcva) == 0.0,
              "CVA, FVA, PFE e gradientes bit a bit iguais com 1 e com 7 threads");
        // Number divide como a * (1/b): o valor pode diferir de double no último bit
        const double dv = std::max(std::fabs(t1.cva / r1.cva - 1.0), std::fabs(t1.fva / r1.fva - 1.0));
        check(dv < 1e-13, fmt("os modos hibrido e fita calculam o mesmo XVA (dif. relativa %.0e)", dv));
        bool pair = true;
        const PathDump p = e1.dump_path(332), q = e1.dump_path(333);
        for (std::size_t k = 0; k < p.z.size(); ++k) pair = pair && p.z[k] == -q.z[k];
        check(pair, "antithetic: o cenario impar usa -Z do par");
    }

    // ---- 5. as três sensibilidades ------------------------------------------------
    std::printf("\nHibrido x fita completa x bump (CRN):\n");
    struct Case {
        const char* name;
        sample::CsaKind kind;
        GridKind grid;
        FundingScope scope;
        std::size_t paths;
    };
    const Case cases[] = {
        {"sem CSA, mensal", sample::CsaKind::None, GridKind::Monthly, FundingScope::NettingSet, 1024},
        {"threshold, mensal", sample::CsaKind::Threshold, GridKind::Monthly, FundingScope::NettingSet, 1024},
        {"threshold, diaria", sample::CsaKind::Threshold, GridKind::Daily, FundingScope::Portfolio, 64},
    };
    for (const auto& c : cases) {
        sample::Size zc = z;
        if (c.grid == GridKind::Daily) zc.years = 2.0;
        auto cfg = config(c.paths, true, c.grid);
        cfg.funding = c.scope;
        GenericEngine e(sample::market(zc), sample::portfolio(zc, c.kind), fund, cfg);
        const auto h = e.run(SensMode::Hybrid), t = e.run(SensMode::FullTape);
        const double ht = std::max(max_rel(h.dcva, t.dcva), max_rel(h.dfva, t.dfva));
        check(ht < 1e-10, std::string(c.name) + fmt(": hibrido = fita completa (erro max %.1e)", ht));
        const double hb = worst_vs_bump(e, h, 1e-7, 1e-6);
        check(hb < 1e-4, std::string(c.name) + fmt(": hibrido = bump (erro max %.1e)", hb));
    }

    // ---- 6. MTA: a derivada pathwise perde os saltos -----------------------------------
    std::printf("\nMTA (saltos no colateral):\n");
    {
        GenericEngine e(mkt, sample::portfolio(z, sample::CsaKind::Mta), fund, config(20000));
        const auto h = e.run(SensMode::Hybrid);
        auto small = e.config();
        small.n_paths = 512;
        GenericEngine es(mkt, e.netting_sets(), fund, small);
        const auto hs = es.run(SensMode::Hybrid), t = es.run(SensMode::FullTape);
        const double ht = std::max(max_rel(hs.dcva, t.dcva), max_rel(hs.dfva, t.dfva));
        check(ht < 1e-10, fmt("com MTA, hibrido = fita completa (erro max %.1e): os dois perdem os mesmos saltos", ht));
        State d = e.zero_state();
        for (double& x : d.curve[0]) x = 1.0;
        std::printf("         DI paralelo, dCVA por 1 bp; pathwise = %.3f\n", dot(h.dcva, d) * 1e-4);
        // Com bump minúsculo quase nenhum caminho cruza o MTA e o bump "concorda" com o pathwise sem ver
        // os saltos; quando um cruza, o salto vem dividido por eps. O viés, com erro padrão, está no demo.
        for (double eps : {1e-6, 1e-5, 1e-4, 1e-3}) {
            const double b = bump(e, d, eps).dcva * 1e-4;
            std::printf("         bump de %7.2f bp: %.3f (%+.2f%%)\n", eps * 1e4, b, 100 * (b / (dot(h.dcva, d) * 1e-4) - 1));
        }
        const double bf = bump(e, d, 1e-4).dfva;
        check(std::fabs(dot(h.dfva, d) / bf - 1.0) < 1e-3, "o FVA nao usa CSA: hibrido = bump mesmo com MTA");
    }

    // ---- 6b. mta_smooth ---------------------------------------------------------------
    std::printf("\nMTA suavizado (mta_smooth):\n");
    {
        auto swap_ns = [](double mta) {
            GenericNettingSet ns;
            ns.id = "N";
            ns.trades = {fixed_vs_cdi("a", "DI", 0.145, 3.0, 1e7, true)};
            Csa c;
            c.threshold_cpty = c.threshold_own = 5e4;
            c.mta_cpty = c.mta_own = mta;
            ns.csa = c;
            return ns;
        };
        // Dois grupos com MTA no mesmo netting set, vencimentos diferentes, CSA assimétrico.
        // V(0) fica longe do threshold e o saldo de hoje é dado: senão o bump de 5 bp atravessa a
        // quina do exigido em t = 0 (saldo inicial determinístico) e deixa de ser referência.
        GenericNettingSet two = swap_ns(2e5);
        two.trades.push_back(fixed_vs_cdi("b", "DI", 0.14, 1.5, 5e6, true));
        two.trades.push_back(fixed_vs_cdi("c", "NTNB", 0.13, 2.0, 1e7, true));
        two.balance = 0.0;
        two.csa->mta_own = 1e5;
        two.trades.back().csa = two.csa;
        two.trades.back().csa->mta_cpty = 3e5;

        struct Case {
            const char* name;
            GenericNettingSet ns;
            GridKind grid;
            std::size_t paths;
        };
        const Case mta_cases[] = {{"MTA 200 mil, mensal", swap_ns(2e5), GridKind::Monthly, 16000},
                                  {"MTA 500 mil, mensal", swap_ns(5e5), GridKind::Monthly, 16000},
                                  {"MTA 500 mil, diaria", swap_ns(5e5), GridKind::Daily, 1600},
                                  {"2 grupos com MTA, mensal", two, GridKind::Monthly, 16000}};
        for (const auto& c : mta_cases) {
            const int seeds = 6;
            double exact = 0, smooth = 0, ref = 0, diff = 0, diff2 = 0;
            bool same = true;
            for (int k = 0; k < seeds; ++k) {
                auto cfg = config(c.paths, true, c.grid);
                cfg.seed = 500 + static_cast<std::uint64_t>(k);
                cfg.pfe = false;
                GenericEngine e0(mkt, {c.ns}, fund, cfg);
                cfg.mta_smooth = 0.10;
                GenericEngine e1(mkt, {c.ns}, fund, cfg);
                State d = e0.zero_state();
                for (double& x : d.curve[0]) x = 1e-4;
                const auto r0 = e0.run(SensMode::Hybrid), r1 = e1.run(SensMode::Hybrid);
                const double b = bump(e0, d, 5.0).dcva, s = dot(r1.dcva, d);
                exact += dot(r0.dcva, d) / seeds;
                smooth += s / seeds;
                ref += b / seeds;
                diff += (s - b) / seeds;
                diff2 += (s - b) * (s - b) / seeds;
                same = same && r0.cva == r1.cva && r0.fva == r1.fva && max_rel(r1.dfva, r0.dfva) == 0.0;
            }
            const double se = std::sqrt((diff2 - diff * diff) / (seeds - 1));
            check(std::fabs(diff) < 0.2 * std::fabs(exact - ref) && std::fabs(diff) < 4.0 * se,
                  std::string(c.name) + fmt(": delta com w = 10%% %.2f, sem %.2f, bump %.2f", smooth, exact, ref) +
                      fmt(" (dif. %.2f +- %.2f)", diff, se));
            check(same, std::string(c.name) + ": CVA, FVA e delta de FVA identicos bit a bit aos de w = 0");
        }

        auto cfg = config(256);
        cfg.mta_smooth = 0.5;
        two.trades.back().csa->rounding = 1e4;
        for (MtaMethod m : {MtaMethod::Boundary, MtaMethod::Trigger}) {
            cfg.mta_method = m;
            GenericEngine e(mkt, {two}, fund, cfg);
            const auto h = e.run(SensMode::Hybrid), t = e.run(SensMode::FullTape);
            const double ht = std::max(max_rel(h.dcva, t.dcva), max_rel(h.dfva, t.dfva));
            check(ht < 1e-9, std::string(m == MtaMethod::Boundary ? "Boundary" : "Trigger") +
                                 fmt(": hibrido = fita, com rounding num dos grupos (erro max %.1e)", ht));
            if (m == MtaMethod::Boundary)
                check(e.groups_with_rounding() == std::vector<std::string>{"N/trade:c"}, "groups_with_rounding() aponta o grupo");
        }
        // Trigger muda a simulação: o CVA sai um pouco do contratual, e o delta é o da regra suavizada
        cfg = config(4096);
        GenericEngine e0(mkt, {swap_ns(5e5)}, fund, cfg);
        cfg.mta_smooth = 0.10;
        cfg.mta_method = MtaMethod::Trigger;
        GenericEngine e1(mkt, {swap_ns(5e5)}, fund, cfg);
        const auto r0 = e0.run(), r1 = e1.run(SensMode::Hybrid);
        const double bias = r1.cva / r0.cva - 1.0;
        check(bias != 0.0 && std::fabs(bias) < 0.02 && r1.fva == r0.fva, fmt("Trigger, w = 10%%: CVA muda %+.2f%%, FVA nao muda", 100 * bias));
        State d = e1.zero_state();
        d.curve[0][20] = 1.0;
        const double b = bump(e1, d, 1e-8).dcva;
        check(std::fabs(dot(r1.dcva, d) / b - 1.0) < 1e-3, "Trigger: hibrido = bump da propria regra suavizada");
    }

    // ---- 7. curva derivada -----------------------------------------------------------
    std::printf("\nCurva derivada (NTNB = DI + spread):\n");
    {
        // Só fluxos na NTNB: com o numerário fora da conta, delta(DI) - delta(spread) é o do numerário
        GenericNettingSet ns;
        ns.id = "N";
        GenericTrade t;
        t.id = "z";
        t.flows.push_back({"NTNB", 3.0, 1e6, "", {}, {}});
        ns.trades = {t};
        GenericEngine e(mkt, {ns}, fund, config(4096));
        const auto r = e.run(SensMode::Hybrid);
        const std::size_t nb = e.market().curve("NTNB");
        const double hb = worst_vs_bump(e, r, 1e-6, 1e-6);
        check(e.n_factors() == 3 && hb < 1e-5,
              fmt("delta na base e no spread = bump (erro max %.1e); %.0f fatores: a derivada nao acrescenta nenhum", hb,
                  double(e.n_factors())));
        // V = 1e6 P > 0 sempre: dEPE(t)/dspread_j = -h EPE(t) para o balde j >= t, 0 antes. No último
        // balde todas as datas entram, e o numerário (baldes < t) não: base = spread.
        const double last = r.dcva.curve[nb][35], base = r.dcva.curve[0][35];
        check(std::fabs(last / (-r.cva / 12.0) - 1.0) < 1e-12 && std::fabs(base / last - 1.0) < 1e-12,
              "ultimo balde: d/dspread = d/dbase = -h CVA (exato)");
        bool ok = std::fabs(r.dcva.curve[nb][0] - (-r.sets[0].epe[0] / 12.0 * ns.lgd * (1.0 - std::exp(-0.02 / 12.0)))) < 1e-9;
        check(ok && std::fabs(r.dcva.curve[0][0] / (-r.cva / 12.0) - 1.0) < 1e-12,
              "1o balde: o spread so afeta t = 0; a base tambem move o numerario das demais datas");
    }

    // ---- 8. CR01 e FTP01 ----------------------------------------------------------------
    std::printf("\nCR01 e FTP01 so com os perfis:\n");
    {
        auto sets = sample::portfolio(z, sample::CsaKind::Threshold);
        GenericEngine e(mkt, sets, fund, config(512));
        const auto r = e.run();
        const auto cr = cr01(r, e.xva_curves(), 0);
        const auto fv = ftp01(r, e.xva_curves());
        auto s2 = sets;
        s2[0].hazard.values[1] += 1e-4 / s2[0].lgd;
        const double c2 = GenericEngine(mkt, s2, fund, config(512)).run().sets[0].cva - r.sets[0].cva;
        FundingCurves f2 = fund;
        f2.borrow.values[2] += 1e-4;
        f2.lend.values[2] += 1e-4;
        const double v2 = GenericEngine(mkt, sets, f2, config(512)).run().fva - r.fva;
        check(cr[1].cva != 0.0 && std::fabs(cr[1].cva / c2 - 1.0) < 1e-9, fmt("CR01 da faixa 1-3a = resimulacao (%.4f)", cr[1].cva));
        check(fv[2].fva() != 0.0 && std::fabs(fv[2].fva() / v2 - 1.0) < 1e-9, fmt("FTP01 da faixa 3-5a = resimulacao (%.4f)", fv[2].fva()));
    }

    // ---- 9. DVA, FVA com CSA e ColVA ---------------------------------------------------
    const StepCurve own_h{{1, 3, 5, 10}, {0.010, 0.012, 0.015, 0.015, 0.015}};
    auto all_on = [&](GenericConfig c) {  // todas as medidas ligadas
        c.own = {own_h, 0.55};
        c.funding_collateral = FundingCollateral::FromCsa;
        c.col_spread_rec = {{1, 3}, {0.002, 0.003, 0.003}};
        c.col_spread_post = {{1, 3}, {0.001, 0.001, 0.0015}};
        return c;
    };
    auto near = [](double a, double b, double tol = 1e-11) { return std::fabs(a - b) <= tol * std::max(1.0, std::fabs(b)); };

    std::printf("\nParidade com xva.hpp (compute_xva, que o exemplo_a_mao confere a mao):\n");
    {
        // Referência independente: MtM de dump_path -> Csa::call -> perfis -> compute_portfolio_xva
        std::vector<GenericNettingSet> sets(2);
        Csa c;
        c.threshold_cpty = 2e4, c.threshold_own = 1e4, c.mta_cpty = 1e4, c.mta_own = 5e3;
        sets[0].id = "A", sets[1].id = "B";
        sets[0].trades = {fixed_vs_cdi("a", "DI", 0.14, 1.0, 1e7, true)};
        sets[1].trades = {fixed_vs_cdi("b", "NTNB", 0.13, 0.5, 2e7, false)};
        sets[0].csa = sets[1].csa = c;
        sets[1].csa->rehypothecation = false;
        sets[1].hazard.values = {0.03, 0.03, 0.04, 0.04, 0.04};
        auto credit = [](const char* n, const StepCurve& h, double lgd) {
            return CreditCurve(n, {1, 3, 5, 10, 20}, h.values, 1.0 - lgd);
        };
        auto spread = [](const char* n, const StepCurve& s) { return SpreadCurve(n, {1, 3, 5, 10, 20}, s.values); };
        for (bool survival : {true, false})
            for (FundingScope scope : {FundingScope::NettingSet, FundingScope::Portfolio}) {
                auto cfg = all_on(config(128, true, GridKind::Daily));
                cfg.survival_weighting = survival;
                cfg.funding = scope;
                GenericEngine e(mkt, sets, fund, cfg);
                const auto r = e.run();
                const std::size_t E = r.t.size() - 1;
                PortfolioProfile pp;
                pp.sets.resize(2);
                pp.maturity = r.t.back();
                pp.t.assign(r.t.begin(), r.t.end() - 1);
                pp.fund_pos_disc.assign(E, 0.0), pp.fund_neg_disc.assign(E, 0.0);
                for (int n = 0; n < 2; ++n) {
                    auto& p = pp.sets[n];
                    p.id = sets[n].id, p.t = pp.t, p.maturity = pp.maturity;
                    for (auto* v : {&p.epe_disc, &p.ene_disc, &p.fund_pos_disc, &p.fund_neg_disc}) v->assign(E, 0.0);
                }
                for (std::size_t s = 0; s < 128; ++s) {
                    const PathDump d = e.dump_path(s);
                    double held[2] = {c.required(d.mtm[0]), c.required(d.mtm[1])};
                    for (std::size_t i = 0; i < E; ++i) {
                        const double D = std::exp(-d.log_b[i]) / 128.0;
                        double fp = 0.0;
                        for (int n = 0; n < 2; ++n) {
                            const double T = n == 0 ? 1.0 : 0.5, V = d.mtm[i * 2 + n];
                            if (r.t[i] > T - 1e-9) held[n] = 0.0;
                            else if (i >= 10) held[n] = c.call(held[n], d.mtm[(i - 10) * 2 + n]);
                            const double Ex = V - held[n];
                            const double F = V - (sets[n].csa->rehypothecation ? held[n] : std::min(held[n], 0.0));
                            auto& p = pp.sets[n];
                            p.epe_disc[i] += D * std::max(Ex, 0.0), p.ene_disc[i] += D * std::max(-Ex, 0.0);
                            p.fund_pos_disc[i] += D * std::max(F, 0.0), p.fund_neg_disc[i] += D * std::max(-F, 0.0);
                            fp += F;
                        }
                        pp.fund_pos_disc[i] += D * std::max(fp, 0.0), pp.fund_neg_disc[i] += D * std::max(-fp, 0.0);
                    }
                }
                Portfolio pf("P");
                for (int n = 0; n < 2; ++n) {  // o trade é só marcador: o perfil já está pronto
                    NettingSet ns(sets[n].id, sets[n].id, sets[n].id);
                    ns.add_trade({"x" + sets[n].id, "", "", SwapDiPre{0.0, 1.0, 0.10, 1.0, true}});
                    pf.add(ns);
                }
                PortfolioXvaInputs in;
                for (const auto& s : sets) in.counterparties.emplace(s.id, credit(s.id.c_str(), s.hazard, s.lgd));
                in.own = credit("nos", own_h, 0.55);
                in.borrow = spread("b", fund.borrow), in.lend = spread("l", fund.lend);
                in.survival_weighting = survival;
                in.funding = scope == FundingScope::Portfolio ? FundingNetting::Portfolio : FundingNetting::NettingSet;
                const auto x = compute_portfolio_xva(pf, pp, in);
                check(x.dva > 0 && x.fba > 0 && near(r.cva, x.cva) && near(r.dva, x.dva) && near(r.fca, x.fca) &&
                          near(r.fba, x.fba) && near(r.sets[1].dva, x.by_set[1].dva),
                      std::string(survival ? "first-to-default" : "unilateral") +
                          (scope == FundingScope::Portfolio ? ", portfolio" : ", netting set") +
                          fmt(": CVA %.2f, DVA %.2f, FVA %.2f (um grupo com e um sem reuso)", r.cva, r.dva, r.fva));
            }
    }

    std::printf("\nSimetria, CSA perfeito e ColVA:\n");
    {
        auto book = [&](bool rec) {
            GenericNettingSet ns;
            ns.id = rec ? "L" : "S";
            ns.trades = {fixed_vs_cdi("a", "DI", 0.14, 3.0, 1e7, rec), fixed_vs_cdi("b", "NTNB", 0.13, 2.0, 5e6, !rec)};
            ns.csa = sample::csa(sample::CsaKind::Mta, 0.05);
            ns.hazard = own_h;
            ns.lgd = 0.55;
            return ns;
        };
        const auto cfg = all_on(config(2048));
        const auto r = GenericEngine(mkt, {book(true), book(false)}, fund, cfg).run();
        check(r.cva > 0 && near(r.cva, r.dva) && near(r.bcva(), 0.0, 1e-6) && near(r.sets[0].cva, r.sets[1].dva),
              fmt("livro + espelho, mesmo credito e CSA simetrico: CVA %.4f = DVA %.4f, BCVA %.1e", r.cva, r.dva, r.bcva()));
        check(near(r.sets[0].col_rec[20], r.sets[1].col_post[20]), "o colateral recebido de um lado e o entregue do outro");

        GenericNettingSet p;
        p.id = "P";
        p.trades = {fixed_vs_cdi("a", "DI", 0.14, 1.0, 1e7, true)};
        p.csa = Csa{};
        p.csa->mpor_days = 0;
        auto cd = all_on(config(256, true, GridKind::Daily));
        const auto rr = GenericEngine(mkt, {p}, fund, cd).run();
        p.csa->rehypothecation = false;
        const auto rn = GenericEngine(mkt, {p}, fund, cd).run();
        cd.funding_collateral = FundingCollateral::None;
        const auto r0 = GenericEngine(mkt, {p}, fund, cd).run();
        check(std::fabs(rr.fca) + std::fabs(rr.fba) < 1e-6 && rr.cva < 1e-6 && rr.dva < 1e-6,
              fmt("CSA diario perfeito com reuso: FCA %.1e, FBA %.1e, CVA %.1e", rr.fca, rr.fba, rr.cva));
        check(rn.fca > 1.0 && near(rn.fca, r0.fca) && rn.fba < 1e-6,
              fmt("sem reuso: FCA %.2f = o de quem nao tem CSA (%.2f), FBA %.1e", rn.fca, r0.fca, rn.fba));

        // ColVA
        auto one = book(true);
        auto cz = all_on(config(512));
        cz.col_spread_rec = cz.col_spread_post = flat_curve(0.0);
        const auto z0 = GenericEngine(mkt, {one}, fund, cz).run(SensMode::Hybrid);
        check(z0.colva == 0.0 && z0.colva_se == 0.0 && dot(z0.dcolva, z0.dcolva) == 0.0 && near(z0.total(), z0.cva - z0.dva + z0.fva),
              "spreads de colateral zero: ColVA e o seu gradiente sao exatamente 0");
        cz.col_spread_rec = cz.col_spread_post = flat_curve(0.004);
        cz.survival_weighting = false;
        GenericEngine es(mkt, {one}, fund, cz);
        const auto rs = es.run();
        std::vector<std::size_t> node;  // nó de cada data de exposição
        for (std::size_t i = 0, k = 0; i < es.n_nodes() && k + 1 < rs.t.size(); ++i)
            if (std::fabs(es.node_time(i) - rs.t[k]) < 1e-9) node.push_back(i), ++k;
        double ref = 0.0;
        for (std::size_t s = 0; s < 512; ++s) {
            const PathDump d = es.dump_path(s);
            for (std::size_t k = 0; k + 1 < rs.t.size(); ++k)
                ref += std::exp(-d.log_b[node[k]]) * (d.mtm[k] - d.exposure[k]) * (rs.t[k + 1] - rs.t[k]) / 512.0;
        }
        check(rs.colva != 0.0 && near(rs.colva, 0.004 * ref, 1e-9),
              fmt("spread simetrico s: ColVA %.4f = s E[int D C dt] = %.4f", rs.colva, 0.004 * ref));
    }

    std::printf("\nCVA, DVA, FVA e ColVA: hibrido x fita x bump:\n");
    {
        using Grad = State GenericResult::*;
        const Grad grads[] = {&GenericResult::dcva, &GenericResult::ddva, &GenericResult::dfva, &GenericResult::dcolva};
        struct Case {
            const char* name;
            sample::CsaKind kind;
            GridKind grid;
            FundingScope scope;
            bool reuse;
            std::size_t paths;
        };
        const Case va_cases[] = {
            {"sem CSA, mensal", sample::CsaKind::None, GridKind::Monthly, FundingScope::NettingSet, true, 512},
            {"threshold com reuso, mensal", sample::CsaKind::Threshold, GridKind::Monthly, FundingScope::NettingSet, true, 512},
            {"threshold sem reuso, mensal", sample::CsaKind::Threshold, GridKind::Monthly, FundingScope::Portfolio, false, 512},
            {"threshold sem reuso, diaria", sample::CsaKind::Threshold, GridKind::Daily, FundingScope::NettingSet, false, 64},
        };
        for (const auto& c : va_cases) {
            sample::Size zc = z;
            zc.years = c.grid == GridKind::Daily ? 1.5 : 3.0;
            auto ns = sample::portfolio(zc, c.kind);
            for (auto& s : ns) {
                if (s.csa) s.csa->rehypothecation = c.reuse;
                for (auto& t : s.trades)
                    if (t.csa) t.csa->rehypothecation = c.reuse;
            }
            auto cfg = all_on(config(c.paths, true, c.grid));
            cfg.funding = c.scope;
            GenericEngine e(sample::market(zc), ns, fund, cfg);
            const auto h = e.run(SensMode::Hybrid), t = e.run(SensMode::FullTape);
            double ht = 0.0, hb = 0.0;
            for (Grad g : grads) ht = std::max(ht, max_rel(h.*g, t.*g));
            for (const auto& d : directions(e, 1e-7, 1e-6)) {
                const BumpResult b = bump(e, d.d, d.eps);
                const double num[] = {b.dcva, b.ddva, b.dfva, b.dcolva}, lvl[] = {h.cva, h.dva, h.fva, h.colva};
                for (int m = 0; m < 4; ++m)
                    if (num[m] != 0.0 || dot(h.*grads[m], d.d) != 0.0)
                        hb = std::max(hb, std::fabs(dot(h.*grads[m], d.d) - num[m]) /
                                              std::max(std::fabs(num[m]), 1e-2 * std::fabs(lvl[m])));
            }
            const bool col = c.kind == sample::CsaKind::None ? h.colva == 0.0 : h.colva != 0.0;
            check(ht < 1e-9 && hb < 1e-4 && h.dva > 0.0 && col,
                  std::string(c.name) + fmt(": hibrido = fita (%.1e) = bump (%.1e) nas 4 medidas", ht, hb));
        }

        // MTA: o termo de fronteira em todas as medidas que dependem do saldo
        for (bool reuse : {true, false}) {
            GenericNettingSet ns;
            ns.id = "N";
            ns.trades = {fixed_vs_cdi("a", "DI", 0.145, 3.0, 1e7, true)};
            Csa c;
            c.threshold_cpty = c.threshold_own = 5e4;
            c.mta_cpty = c.mta_own = 3e5;
            c.rehypothecation = reuse;
            ns.csa = c;
            ns.balance = 0.0;
            const int seeds = 8;
            double path[4]{}, smooth[4]{}, ref[4]{}, s1[4]{}, s2[4]{}, tape = 0.0;
            bool same = true;
            for (int k = 0; k < seeds; ++k) {
                auto cfg = all_on(config(16000));
                cfg.pfe = false;
                cfg.seed = 900 + static_cast<std::uint64_t>(k);
                GenericEngine e0(mkt, {ns}, fund, cfg);
                cfg.mta_smooth = 0.15;
                GenericEngine e1(mkt, {ns}, fund, cfg);
                State d = e0.zero_state();
                for (double& x : d.curve[0]) x = 1e-4;
                const auto r0 = e0.run(SensMode::Hybrid), r1 = e1.run(SensMode::Hybrid);
                same = same && r0.cva == r1.cva && r0.dva == r1.dva && r0.fva == r1.fva && r0.colva == r1.colva;
                const BumpResult b = bump(e0, d, 5.0);
                const double num[] = {b.dcva, b.ddva, b.dfva, b.dcolva};
                for (int m = 0; m < 4; ++m) {
                    const double v = dot(r1.*grads[m], d);
                    path[m] += dot(r0.*grads[m], d) / seeds;
                    smooth[m] += v / seeds;
                    ref[m] += num[m] / seeds;
                    s1[m] += (v - num[m]) / seeds;
                    s2[m] += (v - num[m]) * (v - num[m]) / seeds;
                }
                if (k == 0) {
                    cfg.n_paths = 256;
                    GenericEngine e2(mkt, {ns}, fund, cfg);
                    const auto h = e2.run(SensMode::Hybrid), t = e2.run(SensMode::FullTape);
                    for (Grad g : grads) tape = std::max(tape, max_rel(h.*g, t.*g));
                }
            }
            const char* names[] = {"CVA", "DVA", "FVA", "ColVA"};
            const std::string tag = reuse ? "MTA 300 mil, com reuso" : "MTA 300 mil, sem reuso";
            for (int m = 0; m < 4; ++m) {
                const double se = std::sqrt((s2[m] - s1[m] * s1[m]) / (seeds - 1));
                check(std::fabs(s1[m]) < 4.0 * se + 1e-3 * std::fabs(ref[m]) &&
                          std::fabs(s1[m]) < 0.25 * std::fabs(path[m] - ref[m]),
                      tag + ", " + names[m] + fmt(": w = 15%% %.4f, pathwise %.4f, bump %.4f", smooth[m], path[m], ref[m]) +
                          fmt(" (dif. %.4f +- %.4f)", s1[m], se));
            }
            check(same && tape < 1e-9, tag + fmt(": XVAs identicos aos de w = 0; hibrido = fita (%.1e)", tape));
        }
    }

    std::printf("\nCR01, own CR01, FTP01 e ColSpread01 contra nova simulacao:\n");
    for (bool survival : {true, false}) {
        auto cfg = all_on(config(256));
        cfg.survival_weighting = survival;
        const auto sets = sample::portfolio(z, sample::CsaKind::Threshold);
        GenericEngine e(mkt, sets, fund, cfg);
        const auto r = e.run();
        const auto c = e.xva_curves();
        double worst = 0.0;
        auto compare = [&](const XvaMeasures& a, const GenericEngine& q) {
            const auto b = q.run();
            const double d[] = {b.cva - r.cva, b.dva - r.dva, b.fca - r.fca, b.fba - r.fba, b.colva - r.colva};
            const double v[] = {a.cva, a.dva, a.fca, a.fba, a.colva};
            for (int m = 0; m < 5; ++m) worst = std::max(worst, std::fabs(v[m] - d[m]) / std::max(std::fabs(d[m]), 1e-3));
        };
        auto s2 = sets;
        s2[1].hazard.values[1] += 1e-4 / s2[1].lgd;
        const auto k = cr01(r, c, 1)[1];
        compare(k, GenericEngine(mkt, s2, fund, cfg));
        auto c2 = cfg;
        c2.own.hazard.values[1] += 1e-4 / c2.own.lgd;
        const auto o = own_cr01(r, c)[1];
        compare(o, GenericEngine(mkt, sets, fund, c2));
        FundingCurves f2 = fund;
        f2.borrow.values[1] += 1e-4, f2.lend.values[1] += 1e-4;
        compare(ftp01(r, c)[1], GenericEngine(mkt, sets, f2, cfg));
        c2 = cfg;
        c2.col_spread_rec.values[1] += 1e-4, c2.col_spread_post.values[1] += 1e-4;
        const auto s = col_spread01(r, c)[1];
        compare(s, GenericEngine(mkt, sets, fund, c2));
        // sem ponderação, o crédito de um lado não toca nas medidas do outro
        const bool cross = survival ? k.dva != 0.0 && k.fva() != 0.0 && o.cva != 0.0 && o.fva() != 0.0 && k.colva != 0.0
                                    : k.dva == 0.0 && k.fva() == 0.0 && o.cva == 0.0 && o.fva() == 0.0 && k.colva == 0.0;
        check(worst < 1e-6 && cross && s.colva != 0.0 && s.cva == 0.0,
              std::string(survival ? "first-to-default" : "unilateral") +
                  fmt(": erro max %.1e nas 5 parcelas (CR01 %.3f, DVA01 %.3f)", worst, k.cva, o.dva));
    }

    std::printf("\n%s (%d falhas)\n", g_failures ? "FALHOU" : "TUDO OK", g_failures);
    return g_failures ? 1 : 0;
}

static int stress_tests() {
    sample::Size z;
    z.years = 4.0;
    const GenericMarket mkt = sample::market(z);
    const FundingCurves fund;
    const StepCurve own_h{{1, 3, 5, 10}, {0.010, 0.012, 0.015, 0.015, 0.015}};
    auto all_on = [&](GenericConfig c) {  // todas as medidas ligadas
        c.own = {own_h, 0.55};
        c.funding_collateral = FundingCollateral::FromCsa;
        c.col_spread_rec = {{1, 3}, {0.002, 0.003, 0.003}};
        c.col_spread_post = {{1, 3}, {0.001, 0.001, 0.0015}};
        return c;
    };

    // ---- 10. O precificador único sob estresse ------------------------------------------
    // Os fluxos de caixa são refeitos aqui, por fora do motor, a partir de log B e dos ativos do
    // caminho. Duas igualdades:  V(0) = E[ sum D CF ]   e   V(0) = E[ D(t) V(t) + sum_{T<=t} D CF ].
    std::printf("\nPrecificador unico sob estresse (CDI com spread/leverage, inicio, amortizacao, IPCA Reset):\n");
    {
        auto mk = mkt;
        for (auto& c : mk.curves)
            for (auto& row : c.vol)
                for (double& s : row) s *= 3.0;  // vol alta: a convexidade precisa aparecer acima do erro de MC
        // índice de preços: a "estrangeira" é a curva real
        const std::size_t M = mk.curves[0].f0.size();
        CurveRiskFactors real;
        real.name = "REAL";
        real.f0.assign(M, 0.065);
        real.vol = {std::vector<double>(M, 0.025), std::vector<double>(M, 0.0)};
        for (std::size_t d = 0; d < M; ++d) real.vol[1][d] = 0.015 * (1.0 - 2.0 * std::exp(-0.03 * static_cast<double>(d)));
        mk.curves.push_back(real);
        mk.scalars.push_back({"IPCA", 7700.0, 0.04, RateDifferential("DI", "REAL")});
        {
            std::vector<std::string> names(mk.corr.size() + 3);
            for (const auto& [n, i] : mk.corr.index()) names[i] = n;
            const std::size_t n0 = mk.corr.size(), n1 = n0 + 3;
            names[n0] = "REAL#0", names[n0 + 1] = "REAL#1", names[n0 + 2] = "IPCA";
            std::vector<double> R(n1 * n1, 0.0);
            for (std::size_t i = 0; i < n1; ++i)
                for (std::size_t j = 0; j < n1; ++j) R[i * n1 + j] = i < n0 && j < n0 ? mk.corr.rho(names[i], names[j]) : i == j;
            auto put = [&](const char* a, std::size_t b, double v) {
                const std::size_t i = mk.corr.at(a);
                R[i * n1 + b] = R[b * n1 + i] = v;
            };
            put("DI#0", n0, 0.5), put("DI#0", n0 + 2, 0.3);
            R[n0 * n1 + n0 + 2] = R[(n0 + 2) * n1 + n0] = -0.2;
            mk.corr = CorrelationData(names, R);
        }

        struct Case {
            std::string name;
            GenericTrade t;
            std::vector<GenericCdiLeg> cdi;
            std::vector<InflationLeg> infl;
            std::vector<std::pair<double, double>> fixed;
            GridKind grid = GridKind::Monthly;
            bool convex = false;  // a convexidade deste caso é visível acima do erro de Monte Carlo?
        };
        std::vector<Case> all;
        const double N = 1e6, m1 = 1.0 / 12.0;
        const std::vector<double> semi{0.5, 1.0, 1.5, 2.0, 2.5, 3.0};
        auto cdi = [&](const char* name, double lev, double spr, CdiSpread kind = CdiSpread::Compounded) {
            Case c;
            c.name = name;
            c.cdi = {{N, semi, 1.0, lev, spr, kind}};
            c.convex = lev != 1.0;
            return c;
        };
        all.push_back(cdi("CDI + 80 bp", 1.0, 0.0080));
        all.push_back(cdi("CDI - 50 bp", 1.0, -0.0050));
        all.push_back(cdi("CDI + 80 bp aditivo", 1.0, 0.0080, CdiSpread::Additive));
        all.push_back(cdi("110% do CDI", 1.10, 0.0));
        all.push_back(cdi("85% do CDI", 0.85, 0.0));
        all.push_back(cdi("200% do CDI + 80 bp", 2.0, 0.0080));
        {
            Case c;
            c.name = "ja iniciado, 110% + 80 bp, com accrued e datas vencidas";
            c.cdi = {{N, {-0.25, 0.25, 0.75, 1.25}, 1.0331, 1.10, 0.0080, CdiSpread::Compounded, -0.75, {1e5, 2e5, 3e5, 4e5}}};
            all.push_back(c);
            c.name = "ja iniciado, CDI + 80 bp, com accrued e datas vencidas";
            c.cdi[0].leverage = 1.0;
            all.push_back(c);
        }
        for (double lev : {1.0, 1.5}) {
            Case c;
            c.name = lev == 1.0 ? "inicio em 1 ano, CDI + 80 bp" : "inicio em 1 ano, 150% do CDI";
            c.cdi = {{N, {1.5, 2.0, 3.0}, 1.0, lev, 0.0080, CdiSpread::Compounded, 1.0}};
            c.convex = lev != 1.0;
            all.push_back(c);
        }
        {
            Case c;  // amortização irregular: semestral, depois mensal
            c.name = "amortizante irregular: CDI + 60 bp x IPCA + 7,50%";
            GenericCdiLeg l{N, {0.5, 1.0, 13 * m1, 14 * m1, 15 * m1, 1.5, 2.5}, 1.0, 1.0, 0.0060};
            l.amort = {0.0, 1e5, 1e5, 1e5, 2e5, 2e5, 3e5};
            InflationLeg i{"DI", "IPCA", -N, 0.0750, 0.0, 7700.0, l.pay_dates, l.pay_dates, l.amort, false};
            c.cdi = {l}, c.infl = {i};
            all.push_back(c);
            c.name = "amortizante, IPCA Reset com indice defasado 1 mes";
            c.infl[0].reset = true;
            c.infl[0].index_base = 7650.0;
            for (double& x : c.infl[0].index_dates) x -= m1;
            all.push_back(c);
            c.name = "IPCA Reset longo, defasado 3 meses";
            c.cdi.clear();
            c.infl[0].pay_dates = {1.0, 2.0, 4.0}, c.infl[0].index_dates = {0.75, 1.75, 3.75}, c.infl[0].amort.clear();
            c.convex = true;
            all.push_back(c);
        }
        {
            Case c;  // LINEAR ACT/360 em juros simples contra BUS/252 composto, datas fora do mês, grade diária
            c.name = "ACT/360 linear x 105% CDI x IPCA Reset, grade diaria";
            c.grid = GridKind::Daily;
            const std::vector<double> dates{60.0 / 252, 123.0 / 252, 188.0 / 252, 250.0 / 252};
            c.cdi = {{N, dates, 1.0, 1.05, 0.0}};
            const int act[] = {90, 92, 92, 91};
            for (int j = 0; j < 4; ++j) c.fixed.push_back({dates[j], -0.5 * N * (0.06 * act[j] / 360.0 + (j == 3))});
            c.infl = {{"DI", "IPCA", -0.5 * N, 0.08, 0.0, 7700.0, dates, {39.0 / 252, 102.0 / 252, 167.0 / 252, 229.0 / 252}, {}, true}};
            all.push_back(c);
        }
        using Grad = State GenericResult::*;
        const Grad grads[] = {&GenericResult::dcva, &GenericResult::ddva, &GenericResult::dfva, &GenericResult::dcolva};
        for (auto& c : all) {
            c.t.id = "T";
            c.t.cdi = c.cdi;
            for (const auto& i : c.infl) add_inflation_leg(c.t, i);
            for (auto [T, a] : c.fixed) c.t.flows.push_back({"DI", T, a, "", {}, {}});
            GenericNettingSet ns;
            ns.id = "S";
            ns.trades = {c.t};
            const bool daily = c.grid == GridKind::Daily;
            const std::size_t n = daily ? 4000 : 16000;
            auto cfg = config(n, true, c.grid);
            cfg.pfe = false;
            GenericEngine e(mk, {ns}, fund, cfg);
            const auto t = e.run().t;
            std::size_t mid = 0;  // data de conferência: depois do 1o pagamento, no meio de um período
            while (mid + 2 < t.size() && t[mid] < (daily ? 0.4 : 1.2) - 1e-9) ++mid;  // t.back() nao e exposicao
            // posição do IPCA entre os ativos ativos do dump: é o único
            auto node = [&](double T) {
                std::size_t i = 0;
                while (std::fabs(e.node_time(i) - T) > 1e-9) ++i;
                return i;
            };
            double s1[2]{}, s2[2]{}, v0 = 0.0;
            for (std::size_t p = 0; p < n; p += 2) {
                double x[2]{};
                for (std::size_t q = p; q < p + 2; ++q) {
                    const PathDump d = e.dump_path(q);
                    v0 = d.mtm[0];
                    auto lnB = [&](double T) { return T <= 0.0 ? 0.0 : d.log_b[node(T)]; };
                    auto pay = [&](double T, double cf) {
                        const double v = 0.5 * std::exp(-lnB(T)) * cf;
                        x[0] += v;
                        if (T <= t[mid] + 1e-9) x[1] += v;
                    };
                    for (const auto& l : c.cdi) {
                        double bal = l.notional, S = l.start;
                        for (std::size_t j = 0; j < l.pay_dates.size(); ++j) {
                            const double T = l.pay_dates[j], tau = T - S;
                            const double am = j + 1 == l.pay_dates.size() ? bal : l.amort.empty() ? 0.0 : l.amort[j];
                            if (T > 0.0) {
                                const double A = std::exp(l.leverage * (lnB(T) - lnB(S))) * (S <= 0.0 ? l.accrued : 1.0);
                                pay(T, bal * (l.spread_kind == CdiSpread::Compounded ? A * std::pow(1 + l.spread, tau) - 1
                                                                                      : A - 1 + l.spread * tau) + am);
                            }
                            bal -= am, S = T;
                        }
                    }
                    for (const auto& l : c.infl) {
                        double bal = std::fabs(l.notional), S = l.start, I0 = l.index_base;
                        for (std::size_t j = 0; j < l.pay_dates.size(); ++j) {
                            const double T = l.pay_dates[j], g = std::pow(1 + l.coupon, T - S), I = d.spots[node(l.index_dates[j])];
                            const double am = j + 1 == l.pay_dates.size() ? bal : l.amort.empty() ? 0.0 : l.amort[j];
                            pay(T, (l.notional < 0 ? -1.0 : 1.0) *
                                       (l.reset ? bal * (g * I / I0 - 1) + am : (bal * (g - 1) + am) * I / I0));
                            if (l.reset) I0 = I;
                            bal -= am, S = T;
                        }
                    }
                    for (auto [T, a] : c.fixed) pay(T, a);
                    x[1] += 0.5 * std::exp(-d.log_b[node(t[mid])]) * d.mtm[mid];
                }
                for (int j = 0; j < 2; ++j) s1[j] += x[j], s2[j] += x[j] * x[j];
            }
            const double np = static_cast<double>(n) / 2;
            double dif[2], se[2];
            for (int j = 0; j < 2; ++j) {
                dif[j] = s1[j] / np - v0;
                se[j] = std::sqrt(std::max(s2[j] / np - s1[j] / np * (s1[j] / np), 0.0) / np);
            }
            check(std::fabs(dif[0]) < 4 * se[0] + 1e-2 && std::fabs(dif[1]) < 4 * se[1] + 1e-2,
                  c.name + fmt(": V(0) = %.2f", v0) + fmt("; fluxos %+.2f (+- %.2f)", dif[0], se[0]) +
                      fmt("; em t %+.2f (+- %.2f)", dif[1], se[1]));
            if (c.convex) {  // sem vol o K some: V(0) muda mais que o erro de MC, logo o teste acima o enxerga
                auto m0 = mk;
                for (auto& q : m0.curves)
                    for (auto& row : q.vol) std::fill(row.begin(), row.end(), 0.0);
                for (auto& q : m0.scalars) q.vol = 0.0;
                auto c1 = cfg;
                c1.n_paths = 2;
                const double k = v0 - GenericEngine(m0, {ns}, fund, c1).dump_path(0).mtm[0];
                check(std::fabs(k) > 5 * se[0], fmt("   a convexidade vale %+.2f, acima do erro de MC", k));
            }
            // adjoint, com CSA de threshold sem reuso e todas as medidas ligadas
            ns.csa = sample::csa(sample::CsaKind::Threshold, 0.02);
            ns.csa->rehypothecation = false;
            auto ca = all_on(config(daily ? 32 : 256, true, c.grid));
            ca.vega = true;
            GenericEngine ea(mk, {ns}, fund, ca);
            const auto h = ea.run(SensMode::Hybrid), ft = ea.run(SensMode::FullTape);
            double ht = 0.0, hb = 0.0;
            for (Grad g : grads) ht = std::max(ht, max_rel(h.*g, ft.*g));
            for (const auto& d : directions(ea, 1e-7, 1e-6)) {
                const BumpResult b = bump(ea, d.d, d.eps);
                const double num[] = {b.dcva, b.ddva, b.dfva, b.dcolva}, lvl[] = {h.cva, h.dva, h.fva, h.colva};
                for (int m = 0; m < 4; ++m)
                    hb = std::max(hb, std::fabs(dot(h.*grads[m], d.d) - num[m]) /
                                          std::max({std::fabs(num[m]), 1e-2 * std::fabs(lvl[m]), 1e-6}));
            }
            check(ht < 1e-9 && hb < 1e-4, fmt("   hibrido = fita (%.1e) = bump (%.1e) nas 4 medidas", ht, hb));
            // vega, com a convexidade K dos fluxos lognormais; e o delta sem vega (a passada para a frente)
            ca.vega = false;
            const auto fw = GenericEngine(mk, {ns}, fund, ca).run(SensMode::Hybrid);
            double hv = 0.0, fd = 0.0;
            for (int m = 0; m < 4; ++m)
                hv = std::max(hv, max_rel(h.*kVegas[m], ft.*kVegas[m])), fd = std::max(fd, max_rel(fw.*kDeltas[m], h.*kDeltas[m]));
            const double vb = worst_vega(ea, h, 1e-5);
            check(hv < 1e-9 && vb < 1e-4 && fd < 1e-9, fmt("   vega: hibrido = fita (%.1e) = bump (%.1e); delta igual sem vega (%.1e)", hv, vb, fd));
        }
        // casos invalidos
        auto rejects = [&](GenericTrade t) {
            t.id = "X";
            GenericNettingSet ns;
            ns.id = "S", ns.trades = {t};
            try {
                GenericEngine(mk, {ns}, fund, config(2));
            } catch (const std::invalid_argument&) {
                return true;
            }
            return false;
        };
        GenericTrade a, b, c;
        a.cdi = {{N, {1.0, 2.0}, 1.0, 1.0, 0.0, CdiSpread::Compounded, 0.0, {2e5, 2e5}}};
        b.cdi = {{N, {1.0, 2.0}, 1.0, 1.0, 0.0, CdiSpread::Compounded, 1.5}};
        c.flows = {{"DI", 1.0, 1.0, "IPCA", 0.5, {}, false, 0.0, true, 0.75}};
        check(rejects(a) && rejects(b) && rejects(c), "recusa amortizacao que nao fecha, inicio depois do pagamento e reset depois do fixing");
    }

    std::printf("\n%s (%d falhas)\n", g_failures ? "FALHOU" : "TUDO OK", g_failures);
    return g_failures ? 1 : 0;
}

// Sem argumento roda tudo; o ctest roda as três partes como testes separados, para usar -j.
int main(int argc, char** argv) {
    const std::string part = argc > 1 ? argv[1] : "";
    if (part == "base") return base_tests();
    if (part == "estresse") return stress_tests();
    if (part == "vega") return vega_tests();
    return base_tests() | stress_tests() | vega_tests();
}
