// Monte Carlo genérico dirigido por metadados (docs/arquitetura/arquitetura_xva_aad_producao.md): híbrido x AAD completo x bump.
//
//   demo_generic_mc                                       cenário padrão (segundos)
//   demo_generic_mc --curves 5 --spots 40 --trades 200 --years 10 --paths 5000 --threads 8
//   demo_generic_mc --daily --csa threshold --years 2
//   demo_generic_mc --vega                                acrescenta as vegas (fatores PCA e spots)
//   demo_generic_mc --export out/xva_report.json          grava o JSON lido por tools/plot_xva.py
//   demo_generic_mc --export-path 123 out/path.json       um cenario isolado em JSON
//   demo_generic_mc --dump-path 123                       um cenário isolado, para depurar
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// psapi.h depende de windows.h
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

#include "qf/xasset/generic_mc.hpp"
#include "qf/xasset/generic_mc_sample.hpp"
#include "xva_report.hpp"

using namespace qf::xa::gmc;

static double peak_mb() {  // pico de RAM do processo até agora
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS c{};
    K32GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c);
    return static_cast<double>(c.PeakWorkingSetSize) / 1048576.0;
#else
    rusage u{};
    getrusage(RUSAGE_SELF, &u);
    return static_cast<double>(u.ru_maxrss) / 1024.0;
#endif
}
static void title(const char* s) {
    std::printf("\n==============================================================================\n %s\n"
                "==============================================================================\n", s);
}

struct Options {
    sample::Size size;
    GenericConfig cfg;
    sample::CsaKind csa = sample::CsaKind::Threshold;
    std::size_t bumps = 24;
    bool tape = true, mta_study = true, reuse = true, vega = false;
    double own_bp = 90.0, col_rec_bp = 10.0, col_post_bp = 5.0;  // spreads em bp ao ano
    Options() { cfg.funding_collateral = FundingCollateral::FromCsa; }
    double kva_cost = 0.0, capital_ratio = 0.08;
    bool kva_addon = false;
    double margin = 0.0;
    long long dump = -1;
    std::string export_file, export_path_file;
};

static void usage() {
    std::printf(
        "opcoes: --curves N  --spots N  --trades N  --years T  --paths N  --threads N  --seed N\n"
        "        --daily  --no-antithetic  --csa none|threshold|mta  --funding netting|portfolio\n"
        "        --own-spread BP (0: CVA unilateral)  --no-survival-weighting\n"
        "        --fva-collateral none|csa  --no-reuse  --col-spread-rec BP  --col-spread-post BP\n"
        "        --bumps N (fatores conferidos por bump)  --vega  --no-tape  --no-mta-study  --dump-path ID\n"
        "        --margin REAIS (margem inicial inventada em cada netting set, metade depois de 2 anos)\n"
        "        --kva GAMMA (ex.: 0.10)  --capital-ratio X (0.08)  --ead epe|addon\n"
        "        --mta-smooth W (0 a 1; 0 = pathwise)  --mta-method boundary|trigger\n"
        "        --export ARQ.json  --export-path ID ARQ.json  (depois: py tools/plot_xva.py ARQ.json)\n");
}
static Options parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (++i >= argc) throw std::invalid_argument("falta o valor de " + a);
            return argv[i];
        };
        auto count = [&] {
            const long long v = std::stoll(next());
            if (v < 0) throw std::invalid_argument(a + " precisa ser >= 0");
            return static_cast<std::size_t>(v);
        };
        if (a == "--curves") o.size.curves = count();
        else if (a == "--spots") o.size.spots = count();
        else if (a == "--trades") o.size.trades = count();
        else if (a == "--years") o.size.years = std::stod(next());
        else if (a == "--paths") o.cfg.n_paths = count();
        else if (a == "--threads") o.cfg.n_threads = static_cast<unsigned>(count());
        else if (a == "--seed") o.cfg.seed = count();
        else if (a == "--daily") o.cfg.grid = GridKind::Daily;
        else if (a == "--no-antithetic") o.cfg.antithetic = false;
        else if (a == "--bumps") o.bumps = count();
        else if (a == "--own-spread") o.own_bp = std::stod(next());
        else if (a == "--no-survival-weighting") o.cfg.survival_weighting = false;
        else if (a == "--no-reuse") o.reuse = false;
        else if (a == "--col-spread-rec") o.col_rec_bp = std::stod(next());
        else if (a == "--col-spread-post") o.col_post_bp = std::stod(next());
        else if (a == "--fva-collateral") {
            const std::string v = next();
            if (v != "none" && v != "csa") throw std::invalid_argument("--fva-collateral none|csa");
            o.cfg.funding_collateral = v == "csa" ? FundingCollateral::FromCsa : FundingCollateral::None;
        }
        else if (a == "--kva") o.kva_cost = std::stod(next());
        else if (a == "--margin") o.margin = std::stod(next());
        else if (a == "--capital-ratio") o.capital_ratio = std::stod(next());
        else if (a == "--ead") {
            const std::string v = next();
            if (v != "epe" && v != "addon") throw std::invalid_argument("--ead epe|addon");
            o.kva_addon = v == "addon";
        }
        else if (a == "--no-tape") o.tape = false;
        else if (a == "--vega") o.vega = true;
        else if (a == "--mta-smooth") o.cfg.mta_smooth = std::stod(next());
        else if (a == "--mta-method") {
            const std::string v = next();
            if (v != "boundary" && v != "trigger") throw std::invalid_argument("--mta-method boundary|trigger");
            o.cfg.mta_method = v == "trigger" ? MtaMethod::Trigger : MtaMethod::Boundary;
        }
        else if (a == "--no-mta-study") o.mta_study = false;
        else if (a == "--dump-path") o.dump = static_cast<long long>(count());
        else if (a == "--export") o.export_file = next();
        else if (a == "--export-path") o.dump = static_cast<long long>(count()), o.export_path_file = next();
        else if (a == "--csa") {
            const std::string v = next();
            if (v != "none" && v != "threshold" && v != "mta") throw std::invalid_argument("--csa none|threshold|mta");
            o.csa = v == "none" ? sample::CsaKind::None : v == "mta" ? sample::CsaKind::Mta : sample::CsaKind::Threshold;
        } else if (a == "--funding") {
            const std::string v = next();
            if (v != "netting" && v != "portfolio") throw std::invalid_argument("--funding netting|portfolio");
            o.cfg.funding = v == "portfolio" ? FundingScope::Portfolio : FundingScope::NettingSet;
        } else {
            throw std::invalid_argument("opcao desconhecida: " + a);
        }
    }
    if (o.own_bp < 0.0) throw std::invalid_argument("--own-spread precisa ser >= 0");
    o.cfg.own.hazard = flat_curve(o.own_bp * 1e-4 / o.cfg.own.lgd);
    o.cfg.col_spread_rec = flat_curve(o.col_rec_bp * 1e-4);
    o.cfg.col_spread_post = flat_curve(o.col_post_bp * 1e-4);
    return o;
}

struct Factor {
    std::string name;
    State dir;
    double eps;
    std::size_t block;  // curva, ou curves.size() para os spots
};
static std::vector<Factor> sampled_factors(const GenericEngine& e, std::size_t n) {
    struct Id {
        std::size_t c, j;
    };
    std::vector<Id> curve_ids, spot_ids;
    const auto& m = e.market();
    for (std::size_t c = 0; c < m.curves.size(); ++c)
        for (std::size_t j = 0; e.curve_active(c) && j < e.active_buckets(); ++j) curve_ids.push_back({c, j});
    for (std::size_t x = 0; x < m.scalars.size(); ++x)
        if (e.scalar_active(x)) spot_ids.push_back({m.curves.size(), x});
    std::vector<Factor> out;
    auto pick = [&](const std::vector<Id>& v, std::size_t k) {
        k = std::min(k, v.size());
        for (std::size_t i = 0; i < k; ++i) {
            const Id id = v[k == 1 ? 0 : i * (v.size() - 1) / (k - 1)];
            State d = e.zero_state();
            const bool spot = id.c == m.curves.size();
            (spot ? d.scalar[id.j] : d.curve[id.c][id.j]) = 1.0;
            out.push_back({spot ? m.scalars[id.j].name : m.curves[id.c].name + "[" + std::to_string(id.j) + "]", d,
                           spot ? 1e-6 * m.scalars[id.j].S0 : 1e-7, id.c});
        }
    };
    const std::size_t ns = std::min(spot_ids.size(), std::max<std::size_t>(n / 4, 1));
    pick(spot_ids, std::min(ns, n));
    pick(curve_ids, n - std::min(ns, n));
    return out;
}
static double block_max(const State& g, std::size_t block) {
    double m = 0.0;
    for (double x : block < g.curve.size() ? g.curve[block] : g.scalar) m = std::max(m, std::fabs(x));
    return m;
}

template <class F>
static double best_of(int n, F&& f) {  // o menor tempo: o menos perturbado pelo resto da máquina
    double t = 1e300;
    for (int i = 0; i < n; ++i) t = std::min(t, f());
    return t;
}

// Vegas: um bump por fator PCA (escala da linha inteira) e por spot, a métrica usual de mesa
static void vega_study(const Options& o, const GenericMarket& mkt, const std::vector<GenericNettingSet>& sets,
                       const GenericResult& h, const GenericResult& v, double t_v, double t_h, double mem_h,
                       double t_hv, double mem_hv) {
    title("3b. Vega: hibrido x AAD completo x bump");
    GenericConfig cfg = o.cfg;
    cfg.vega = true;
    cfg.pfe = false;
    const GenericEngine e(mkt, sets, {}, cfg);
    struct Dir {
        std::string name;
        VolState d;
    };
    std::vector<Dir> dirs;
    std::size_t inputs = 0;
    const VolState vol = e.vols();
    for (std::size_t c = 0; c < mkt.curves.size(); ++c)
        for (std::size_t k = 0; e.curve_active(c) && k < vol.curve[c].size(); ++k) {
            Dir x{mkt.curves[c].factor_name(k), e.zero_vols()};
            x.d.curve[c][k] = vol.curve[c][k];
            dirs.push_back(std::move(x));
            inputs += e.active_buckets() - 1;
        }
    const std::size_t pca = dirs.size();
    for (std::size_t x = 0; x < mkt.scalars.size(); ++x)
        if (e.scalar_active(x)) {
            Dir s{mkt.scalars[x].name, e.zero_vols()};
            s.d.scalar[x] = vol.scalar[x];
            dirs.push_back(std::move(s)), ++inputs;
        }
    std::printf(" %zu vegas: %zu fatores PCA por balde de tenor, e %zu spots\n", inputs, pca, dirs.size() - pca);
    std::printf(" Abaixo, a variacao para +1%% relativo na vol do fator inteiro ou do spot.\n\n");
    std::printf(" %-10s %12s %12s %12s %12s %14s %10s\n", "fator", "CVA", "DVA", "FVA", "ColVA", "CVA por bump", "erro max");
    using Vega = VolState GenericResult::*;
    const Vega ms[] = {&GenericResult::vcva, &GenericResult::vdva, &GenericResult::vfva, &GenericResult::vcolva};
    double err = 0.0, t_bump = 0.0, top[4]{};
    for (const auto& x : dirs)
        for (int m = 0; m < 4; ++m) top[m] = std::max(top[m], std::fabs(dot(v.*ms[m], x.d)));
    // Amostra espalhada quando há mais fatores do que --bumps
    const std::size_t n = std::min(dirs.size(), o.bumps);
    for (std::size_t i = 0; i < n; ++i) {
        const Dir& x = dirs[n == 1 ? 0 : i * (dirs.size() - 1) / (n - 1)];
        const auto t0 = std::chrono::steady_clock::now();
        const BumpResult b = bump_vol(e, x.d, 1e-5);
        t_bump += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const double num[] = {b.dcva, b.ddva, b.dfva, b.dcolva};
        double a[4], w = 0.0;
        for (int m = 0; m < 4; ++m) {
            a[m] = dot(v.*ms[m], x.d);
            if (top[m] > 0.0) w = std::max(w, std::fabs(a[m] - num[m]) / top[m]);
        }
        err = std::max(err, w);
        std::printf(" %-10s %12.2f %12.2f %12.2f %12.2f %14.2f %10.1e\n", x.name.c_str(), 0.01 * a[0], 0.01 * a[1],
                    0.01 * a[2], 0.01 * a[3], 0.01 * num[0], w);
    }
    double same = 0.0;  // o delta com vega sai de outra passada: tem de ser o mesmo
    for (std::size_t c = 0; c <= mkt.curves.size(); ++c) {
        const double m = block_max(h.dcva, c);
        const auto &p = c < mkt.curves.size() ? h.dcva.curve[c] : h.dcva.scalar, &q = c < mkt.curves.size() ? v.dcva.curve[c] : v.dcva.scalar;
        for (std::size_t j = 0; j < p.size() && m > 0.0; ++j) same = std::max(same, std::fabs(p[j] - q[j]) / m);
    }
    double t_t = 0.0, err_t = 0.0;
    if (o.tape) {
        const GenericResult t = e.run(SensMode::FullTape);
        t_t = e.compile_seconds() + t.seconds;
        for (int m = 0; m < 4; ++m) {
            const VolState &a = v.*ms[m], &b = t.*ms[m];
            double big = 0.0, dif = 0.0;
            for (std::size_t c = 0; c < a.curve.size(); ++c, err_t = std::max(err_t, big > 0.0 ? dif / big : 0.0), big = dif = 0.0)
                for (std::size_t k = 0; k < a.curve[c].size(); ++k)
                    for (std::size_t d = 0; d < a.curve[c][k].size(); ++d)
                        dif = std::max(dif, std::fabs(a.curve[c][k][d] - b.curve[c][k][d])), big = std::max(big, std::fabs(b.curve[c][k][d]));
            for (std::size_t x = 0; x < a.scalar.size(); ++x)
                dif = std::max(dif, std::fabs(a.scalar[x] - b.scalar[x])), big = std::max(big, std::fabs(b.scalar[x]));
            err_t = std::max(err_t, big > 0.0 ? dif / big : 0.0);
        }
    }
    if (n) std::printf("\n erro maximo contra o bump: %.1e da maior vega da medida\n", err);
    if (o.tape) std::printf(" erro maximo contra a fita:  %.1e da maior vega do bloco\n", err_t);
    std::printf(" delta de CVA com e sem vega: dif. %.1e\n\n", same);
    std::printf(" %-44s %12s %10s %12s\n", "", "tempo", "x so XVA", "pico de RAM");
    auto line = [&](const std::string& s, double t, double mb) {
        std::printf(" %-44s %10.4f s %10.2f", s.c_str(), t, t / t_v);
        if (mb > 0.0) std::printf(" %9.0f MB", mb);
        std::printf("\n");
    };
    line("so XVA", t_v, 0.0);
    line("hibrido: so deltas", t_h, mem_h);
    line("hibrido: deltas + vegas", t_hv, mem_hv);
    if (o.tape) line("fita completa: deltas + vegas", t_t, peak_mb());
    if (n) {
        const double each = t_bump / double(n);
        line("bump: " + std::to_string(dirs.size()) + " (PCA + spots)" + (n < dirs.size() ? ", projetado" : ""), each * double(dirs.size()), 0.0);
        line("bump: todas as " + std::to_string(inputs) + " vegas, projetado", each * double(inputs), 0.0);
        std::printf("\n deltas + vegas no hibrido: %.0fx mais rapido que so o bump de PCA + spots, sem os deltas\n",
                    each * double(dirs.size()) / t_hv);
    }
}

static std::vector<xva_report::MtaRow> mta_study(const Options& o) {
    std::vector<xva_report::MtaRow> out;

    const bool daily = o.cfg.grid == GridKind::Daily;
    title("4. MTA: vies x variancia do delta de CVA (mta_smooth = w)");
    std::printf(
        " Cada chamada dispara quando |exigido - saldo| cruza o MTA, e o saldo salta. A derivada\n"
        " pathwise (w = 0) nao ve o salto. Referencia: bump da regra exata. Um bump minusculo\n"
        " quase nunca ve o salto; por isso 1, 5 e 10 bp, sempre com erro padrao, sobre 12 sementes.\n"
        "   boundary: preco exato + termo do salto no adjunto    trigger: gatilho suave na simulacao\n"
        " Grade %s, 1 swap de 10 mi (3 anos), threshold 50 mil. DI paralelo, em moeda por bp.\n",
        daily ? "diaria" : "mensal");
    sample::Size z;
    z.years = 3.0;
    const auto mkt = sample::market(z);
    constexpr int seeds = 12;
    struct Stat {  // média e erro padrão entre sementes
        double s = 0.0, s2 = 0.0;
        void add(double x) { s += x / seeds, s2 += x * x / seeds; }
        double se() const { return std::sqrt(std::max(s2 - s * s, 0.0) / (seeds - 1)); }
    };
    for (double mta : {5e4, 2e5, 5e5}) {
        GenericNettingSet ns;
        ns.id = "N";
        ns.trades = {fixed_vs_cdi("a", "DI", 0.145, 3.0, 1e7, true)};
        qf::xa::Csa c;
        c.threshold_cpty = c.threshold_own = 5e4;
        c.mta_cpty = c.mta_own = mta;
        ns.csa = c;
        auto config = [&](int k) {
            GenericConfig cfg;
            cfg.grid = o.cfg.grid;
            cfg.n_threads = o.cfg.n_threads;
            cfg.n_paths = daily ? 1000 : 8000;
            cfg.seed = 1000 + static_cast<std::uint64_t>(k);
            cfg.pfe = false;
            return cfg;
        };
        std::vector<double> cva(seeds), fva(seeds);
        std::printf("\n MTA %.0f mil\n   bump exato:", mta / 1e3);
        double ref = 0.0;
        for (double bp : {1.0, 5.0, 10.0}) {
            Stat s;
            for (int k = 0; k < seeds; ++k) {
                const GenericEngine e(mkt, {ns}, {}, config(k));
                State d = e.zero_state();
                for (double& x : d.curve[0]) x = 1e-4;
                s.add(bump(e, d, bp).dcva);
            }
            if (bp == 5.0) ref = s.s, out.push_back({mta, 0.0, "bump", s.s, s.se()});
            std::printf("   %.0f bp %.3f +- %.3f", bp, s.s, s.se());
        }
        std::printf("\n   %-9s %5s %14s %12s %16s %22s %8s\n", "metodo", "w", "delta", "+- (e.p.)", "vs bump 5 bp",
                    "vies no CVA", "FVA");
        auto row = [&](const char* name, double w, MtaMethod m) {
            Stat s, b;  // s: delta; b: vies no CVA
            bool same = true;
            for (int k = 0; k < seeds; ++k) {
                GenericConfig cfg = config(k);
                cfg.mta_smooth = w;
                cfg.mta_method = m;
                const GenericEngine e(mkt, {ns}, {}, cfg);
                State d = e.zero_state();
                for (double& x : d.curve[0]) x = 1e-4;
                const auto r = e.run(SensMode::Hybrid);
                if (w == 0.0) cva[k] = r.cva, fva[k] = r.fva;
                s.add(dot(r.dcva, d));
                b.add(100.0 * (r.cva / cva[k] - 1.0));
                same = same && r.fva == fva[k];
            }
            std::printf("   %-9s %4.0f%% %14.4g %12.2g %+15.3g%% %+12.3f%% +- %.3f%% %8s\n", name, 100 * w, s.s, s.se(),
                        100.0 * (s.s / ref - 1.0), b.s, b.se(), same ? "igual" : "MUDOU");
            out.push_back({mta, w, name, s.s, s.se()});
        };
        row("pathwise", 0.0, MtaMethod::Boundary);
        for (double w : {0.05, 0.10, 0.20}) row("boundary", w, MtaMethod::Boundary);
        for (double w : {0.05, 0.10, 0.20}) row("trigger", w, MtaMethod::Trigger);
    }
    return out;
}

static const char* csa_name(sample::CsaKind k) {
    return k == sample::CsaKind::None ? "none" : k == sample::CsaKind::Mta ? "mta" : "threshold";
}

static int run(Options o) {
    title("1. Cenario");
    const auto mkt = sample::market(o.size);
    auto sets = sample::portfolio(o.size, o.csa);
    if (o.margin > 0.0)
        for (auto& s : sets) s.margin = InitialMargin{{0.0, 2.0}, {o.margin, 0.5 * o.margin}, {0.002, 0.002}, ""};
    o.cfg.capital.cost = o.kva_cost, o.cfg.capital.ratio = o.capital_ratio;
    o.cfg.capital.method = o.kva_addon ? CapitalMethod::AddOn : CapitalMethod::Epe;
    for (std::size_t n = 0; n < sets.size(); ++n) o.cfg.capital.weights.push_back(corporate_weights(n ? "BB" : "BBB"));  // ratings inventados
    for (const auto& x : mkt.scalars)
        o.cfg.capital.classes[x.name] = x.name == "USDBRL" ? SupervisoryClass::Fx : x.name[0] == 'E' ? SupervisoryClass::Equity : SupervisoryClass::Commodity;
    for (auto& s : sets) {
        if (s.csa) s.csa->rehypothecation = o.reuse;
        for (auto& t : s.trades)
            if (t.csa) t.csa->rehypothecation = o.reuse;
    }
    const GenericEngine e(mkt, sets, {}, o.cfg);
    const std::size_t M = e.active_buckets(), rf = e.n_risk_factors();
    std::printf(" %zu curvas HJM + 1 derivada (NTNB = DI + spread), %zu spots, %zu trades, %.1f anos\n", o.size.curves,
                o.size.spots, o.size.trades, o.size.years);
    std::printf(" grade %s: %zu datas; %zu cenarios%s; CSA %s\n", o.cfg.grid == GridKind::Daily ? "diaria" : "mensal",
                e.n_nodes(), o.cfg.n_paths, o.cfg.antithetic ? " (antithetic)" : "",
                o.csa == sample::CsaKind::None ? "nenhum" : o.csa == sample::CsaKind::Mta ? "threshold + MTA" : "threshold");
    std::printf(" credito proprio %.0f bp%s; FVA %s; colateral: recebido +%.0f bp, entregue +%.0f bp\n", o.own_bp,
                o.cfg.survival_weighting ? ", first-to-default" : ", sem ponderacao por sobrevivencia",
                o.cfg.funding_collateral == FundingCollateral::None ? "sem CSA (F = V)"
                : o.reuse                                           ? "com CSA e reuso"
                                                                    : "com CSA, sem reuso",
                o.col_rec_bp, o.col_post_bp);
    std::printf(" fatores brownianos ativos: %zu de %zu; entradas com delta: %zu\n", e.n_factors(), mkt.corr.size(), rf);
    if (o.cfg.mta_smooth > 0.0)
        std::printf(" mta_smooth = %.0f%% (%s)\n", 100 * o.cfg.mta_smooth,
                    o.cfg.mta_method == MtaMethod::Trigger ? "trigger: o CVA muda" : "boundary: o CVA e o exato");
    for (const auto& g : e.groups_with_rounding())
        std::printf(" AVISO: o grupo %s tem rounding > 0; os degraus do rounding nao entram no delta de CVA\n", g.c_str());
    std::printf(" janela circular do MPOR: %zu linhas\n", e.ring_rows());
    std::size_t base_curves = 0, act_spots = 0;
    for (std::size_t c = 0; c < mkt.curves.size(); ++c) base_curves += e.curve_active(c) && !mkt.curves[c].derived();
    for (std::size_t x = 0; x < mkt.scalars.size(); ++x) act_spots += e.scalar_active(x);
    std::printf(" cubo que NAO e materializado: %.0f MB\n",
                double(o.cfg.n_paths) * double(e.n_nodes()) * double(base_curves * M + act_spots) * 8.0 / 1048576.0);

    if (o.dump >= 0) {
        title("Cenario isolado (dump_path)");
        const PathDump d = e.dump_path(static_cast<std::size_t>(o.dump));
        std::printf(" cenario %zu: CVA %.6f, DVA %.6f, FVA %.6f, ColVA %.6f\n\n %8s", d.scenario, d.cva, d.dva,
                    d.fva, d.colva, "t");
        for (const auto& s : sets) std::printf(" %14s %14s", (s.id + " V").c_str(), (s.id + " V-C").c_str());
        std::printf("\n");
        const std::size_t N = sets.size(), E = d.mtm.size() / N;
        const std::size_t step = o.cfg.grid == GridKind::Daily ? 21 : 1;
        for (std::size_t i = 0; i < E; i += step) {
            std::printf(" %8.4f", o.cfg.grid == GridKind::Daily ? double(i) / kDaysPerYear : double(i) / 12.0);
            for (std::size_t n = 0; n < N; ++n) std::printf(" %14.2f %14.2f", d.mtm[i * N + n], d.exposure[i * N + n]);
            std::printf("\n");
        }
        if (!o.export_path_file.empty()) {
            xva_report::write_path(o.export_path_file, e, d, csa_name(o.csa));
            std::printf("\n gravado: %s\n", o.export_path_file.c_str());
        }
        return 0;
    }

    // Tempos: do metadado ao resultado (compilação + simulação). No bump a compilação é 1x só.
    GenericConfig fast = o.cfg;
    fast.pfe = false;  // bump não precisa de PFE
    GenericResult h, t, v;
    double compile = 0.0;
    const double t_h = best_of(3, [&] {
        const GenericEngine q(mkt, sets, {}, o.cfg);
        h = q.run(SensMode::Hybrid);
        compile = q.compile_seconds();
        return q.compile_seconds() + h.seconds;
    });
    const double mem_h = peak_mb();
    GenericResult hv;  // medido aqui: o pico de RAM do processo ainda não viu a fita
    double t_hv = 0.0, mem_hv = 0.0;
    if (o.vega) {
        GenericConfig cfg = o.cfg;
        cfg.vega = true;
        t_hv = best_of(3, [&] {
            const GenericEngine q(mkt, sets, {}, cfg);
            hv = q.run(SensMode::Hybrid);
            return q.compile_seconds() + hv.seconds;
        });
        mem_hv = peak_mb();
    }
    const GenericEngine eb(mkt, sets, {}, fast);
    const double t_v = best_of(3, [&] { return (v = eb.run()).seconds; });

    title("2. XVA");
    std::printf(" %-22s %16s %14s\n", "", "valor", "erro padrao");
    std::printf(" %-22s %16.2f %14.2f\n %-22s %16.2f %14.2f\n", "CVA", h.cva, h.cva_se, "- DVA", h.dva, h.dva_se);
    std::printf(" %-22s %16.2f %14.2f   (FCA %.2f - FBA %.2f)\n", "+ FVA", h.fva, h.fva_se, h.fca, h.fba);
    std::printf(" %-22s %16.2f %14.2f   (+ e custo)\n", "+ ColVA", h.colva, h.colva_se);
    std::printf(" %-22s %16.2f %14s   %s\n", "+ MVA", h.mva, "", o.margin > 0.0 ? "sem simulacao: o perfil da margem vem pronto" : "sem margem inicial (use --margin)");
    std::printf(" %-22s %16.2f %14s   a deduzir de V(0)\n", "= Total", h.total(), "");
    if (!h.kva.sets.empty()) {
        std::printf(" %-22s %16.2f %14s   (CCR %.2f + CVA %.2f; gamma %.1f%%, capital %.1f%% do RWA, EAD por %s)\n", "+ KVA", h.kva.total(), "", h.kva.ccr, h.kva.cva,
                    100.0 * o.cfg.capital.cost, 100.0 * o.cfg.capital.ratio, o.kva_addon ? "SA-CCR simplificado" : "EPE");
        std::printf(" %-22s %16.2f %14s\n", "= Total com KVA", h.total_with_kva(), "");
        for (std::size_t n = 0; n < h.kva.sets.size(); ++n)
            std::printf("   %-20s %16.2f %14s   capital hoje: CCR %.0f + CVA %.0f\n", h.kva.sets[n].id.c_str(), h.kva.sets[n].total(), "", h.kva.sets[n].k_ccr[0], h.kva.sets[n].k_cva[0]);
    }
    std::printf("\n");
    char peak[32];
    std::snprintf(peak, sizeof peak, "PFE %g%% max", 100.0 * GenericConfig{}.pfe_quantile);
    std::printf(" %-10s %14s %14s %14s %14s\n", "", "CVA", "DVA", "ColVA", peak);
    for (const auto& s : h.sets)
        std::printf(" %-10s %14.2f %14.2f %14.2f %14.0f\n", s.id.c_str(), s.cva, s.dva, s.colva,
                    *std::max_element(s.pfe.begin(), s.pfe.end()));
    const XvaCurves curves = e.xva_curves();
    std::printf("\n Spreads, +1 bp em todas as faixas (so com os perfis, sem resimular):\n %-22s %12s %12s %12s %12s %12s %12s\n",
                "", "CVA", "DVA", "FVA", "ColVA", "MVA", "Total");
    auto line = [](const std::string& name, const std::vector<XvaMeasures>& v) {
        XvaMeasures m;
        for (const auto& x : v) m += x;
        std::printf(" %-22s %12.2f %12.2f %12.2f %12.2f %12.2f %12.2f\n", name.c_str(), m.cva, m.dva, m.fva(), m.colva, m.mva, m.total());
    };
    for (std::size_t n = 0; n < sets.size(); ++n) line("CR01 " + sets[n].id, cr01(h, curves, n));
    line("Own CR01 (DVA01)", own_cr01(h, curves));
    line("FTP01", ftp01(h, curves));
    line("ColSpread01", col_spread01(h, curves));

    title("3. Sensibilidades: hibrido x AAD completo x bump");
    const auto fac = sampled_factors(eb, o.bumps);
    using Grad = State GenericResult::*;
    const std::pair<const char*, Grad> measures[] = {{"CVA", &GenericResult::dcva}, {"DVA", &GenericResult::ddva},
                                                     {"FVA", &GenericResult::dfva}, {"ColVA", &GenericResult::dcolva}, {"MVA", &GenericResult::dmva}};
    // do delta por unidade para +1 bp (curva) ou +1% relativo (spot)
    auto unit = [&](const Factor& f) {
        return f.block < mkt.curves.size() ? 1e-4 : 0.01 * dot(f.dir, e.state());
    };
    double err[5]{}, err_block = 0.0, t_bump = 0.0;
    std::vector<xva_report::BumpRow> rows;
    std::size_t skipped = 0;
    if (!fac.empty()) std::printf(" %-12s %16s %16s %10s\n", "fator", "dCVA hibrido", "dCVA bump", "erro rel.");
    for (std::size_t i = 0; i < fac.size(); ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        const BumpResult b = bump(eb, fac[i].dir, fac[i].eps);
        t_bump += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const double num[] = {b.dcva, b.ddva, b.dfva, b.dcolva, b.dmva};
        const bool spot = fac[i].block == mkt.curves.size();
        rows.push_back({fac[i].name, spot ? "+1%" : "+1 bp", {}, {}, {}});
        for (int m = 0; m < 5; ++m) {
            rows.back().hybrid.push_back(dot(h.*measures[m].second, fac[i].dir) * unit(fac[i]));
            rows.back().bump.push_back(num[m] * unit(fac[i]));
            const State& g = h.*measures[m].second;
            const double a = dot(g, fac[i].dir), top = block_max(g, fac[i].block);
            if (top == 0.0) continue;
            // erro ponto a ponto só onde o delta não é desprezível (> 0,1% do maior do bloco)
            if (std::fabs(num[m]) > 1e-3 * top) err[m] = std::max(err[m], std::fabs(a / num[m] - 1.0)); else ++skipped;
            err_block = std::max(err_block, std::fabs(a - num[m]) / top);
        }
        if (i % std::max<std::size_t>(fac.size() / 8, 1) == 0) {
            const double a = dot(h.dcva, fac[i].dir);
            std::printf(" %-12s %16.6g %16.6g %10.1e\n", fac[i].name.c_str(), a, b.dcva,
                        b.dcva != 0.0 ? std::fabs(a / b.dcva - 1.0) : 0.0);
        }
    }
    const double mem_b = peak_mb();
    double t_t = 0.0, err_t = 0.0, mem_t = 0.0;
    if (o.tape) {
        t_t = best_of(2, [&] {
            const GenericEngine q(mkt, sets, {}, o.cfg);
            t = q.run(SensMode::FullTape);
            return q.compile_seconds() + t.seconds;
        });
        mem_t = peak_mb();
        for (std::size_t i = 0; i < rows.size(); ++i)
            for (const auto& me : measures) rows[i].tape.push_back(dot(t.*me.second, fac[i].dir) * unit(fac[i]));
        for (std::size_t c = 0; c <= mkt.curves.size(); ++c)
            for (const auto& me : measures) {
                const State &a = h.*me.second, &b = t.*me.second;
                const auto &x = c < mkt.curves.size() ? a.curve[c] : a.scalar, &y = c < mkt.curves.size() ? b.curve[c] : b.scalar;
                const double m = block_max(b, c);
                for (std::size_t j = 0; j < x.size() && m > 0.0; ++j) err_t = std::max(err_t, std::fabs(x[j] - y[j]) / m);
            }
    }
    if (!fac.empty())
        std::printf("\n erro maximo relativo do hibrido contra o bump (%zu fatores):\n   CVA %.1e, DVA %.1e, FVA %.1e, ColVA %.1e, MVA %.1e\n"
                    "   (ponto a ponto; %zu deltas < 0,1%% do maior ficam fora) e %.1e do maior delta do bloco\n",
                    fac.size(), err[0], err[1], err[2], err[3], err[4], skipped, err_block);
    if (o.tape) std::printf(" erro maximo relativo do hibrido contra a fita: %.1e do maior delta do bloco\n", err_t);

    const double t_all = fac.empty() ? 2.0 * double(rf) * t_v : t_bump / double(fac.size()) * double(rf);
    std::printf("\n %u threads; compilacao dos trades: %.2f ms (incluida)\n\n", h.threads, compile * 1e3);
    std::printf(" %-36s %12s %10s %12s\n", "", "tempo", "x so XVA", "pico de RAM");
    std::printf(" %-36s %10.4f s %10.2f %12s\n", "so XVA (sem deltas)", t_v, 1.0, "");
    std::printf(" %-36s %10.4f s %10.2f %9.0f MB\n", "hibrido: 5 XVAs e todos os deltas", t_h, t_h / t_v, mem_h);
    std::printf(" %-36s %10.4f s %10.2f %9.0f MB\n", ("bump: todos os " + std::to_string(rf) + " (projetado)").c_str(), t_all,
                t_all / t_v, mem_b);
    if (o.tape) {
        std::printf(" %-36s %10.4f s %10.2f %9.0f MB\n", "AAD completo na fita", t_t, t_t / t_v, peak_mb());
        std::printf("\n fita: ate %zu nos por cenario, %.1f MB somando as threads\n", t.tape_peak_nodes, double(t.tape_bytes) / 1048576.0);
    }
    std::printf("\n speedup do hibrido: %.0fx sobre o bump", t_all / t_h);
    if (o.tape) std::printf(", %.1fx sobre o AAD completo", t_t / t_h);
    std::printf("\n (o pico de RAM e o do processo ate aquela etapa)\n");
    if (o.vega) vega_study(o, mkt, sets, h, hv, t_v, t_h, mem_h, t_hv, mem_hv);
    std::vector<xva_report::MtaRow> mta;
    if (o.mta_study) mta = mta_study(o);
    if (!o.export_file.empty()) {
        xva_report::Extra x;
        x.csa_mode = csa_name(o.csa);
        x.pfe_quantile = o.cfg.pfe_quantile;
        x.vega = o.vega ? &hv : nullptr;
        x.validation = std::move(rows);
        x.mta = std::move(mta);
        x.timings = {{"Só XVA", t_v, 0.0}, {"Híbrido: 5 XVAs + deltas", t_h, mem_h}};
        if (o.vega) x.timings.push_back({"Híbrido: deltas + vegas", t_hv, mem_hv});
        if (o.tape) x.timings.push_back({"Fita completa: deltas", t_t, mem_t});
        x.timings.push_back({"Bump: " + std::to_string(rf) + " deltas", t_all, 0.0, true});
        const auto t0 = std::chrono::steady_clock::now();
        GenericResult free;  // a mesma carteira sem CSA, para mostrar o efeito dele nos perfis
        if (o.csa != sample::CsaKind::None) {
            auto bare = sets;
            for (auto& s : bare) {
                s.csa.reset(), s.balance.reset();
                for (auto& q : s.trades) q.csa.reset();
            }
            free = GenericEngine(mkt, bare, {}, o.cfg).run();
            x.no_csa = &free;
        }
        const auto t1 = std::chrono::steady_clock::now();
        xva_report::write_report(o.export_file, e, h, x);
        const auto t2 = std::chrono::steady_clock::now();
        std::printf("\n gravado: %s (JSON em %.1f ms; perfis sem CSA em %.1f ms)\n", o.export_file.c_str(),
                    std::chrono::duration<double, std::milli>(t2 - t1).count(),
                    std::chrono::duration<double, std::milli>(t1 - t0).count());
    }
    return 0;
}

int main(int argc, char** argv) {
    try {
        if (argc > 1 && (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h")) return usage(), 0;
        return run(parse(argc, argv));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "erro: %s\n", e.what());
        usage();
        return 1;
    }
}
