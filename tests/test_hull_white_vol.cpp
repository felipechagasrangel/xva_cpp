// Vol Hull-White no motor genérico (hull_white_vol.hpp): fórmula fechada, conversão da PCA, correlações e vega por parâmetro.
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "qf/xasset/generic_mc_sample.hpp"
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
static GenericNettingSet one(std::vector<GenericTrade> t) {
    GenericNettingSet n;
    n.id = "N", n.trades = std::move(t), n.hazard = StepCurve{{1, 2}, {0.03, 0.05, 0.06}};
    return n;
}
// covariancia por ano entre as forwards de tenor d (curva a) e e (curva b); b < 0: contra o cambio, por unidade de vol
static double cov(const GenericMarket& m, std::size_t a, std::size_t d, int b, std::size_t e) {
    double s = 0.0;
    const auto& x = m.curves[a];
    for (std::size_t i = 0; i < x.vol.size(); ++i) {
        if (b < 0) { s += x.vol[i][d] * m.corr.rho(x.factor_name(i), "USDBRL"); continue; }
        const auto& y = m.curves[static_cast<std::size_t>(b)];
        for (std::size_t j = 0; j < y.vol.size(); ++j) s += x.vol[i][d] * m.corr.rho(x.factor_name(i), y.factor_name(j)) * y.vol[j][e];
    }
    return s;
}
// maior diferenca de covariancia entre dois mercados (DI, USD, cruzada e com o cambio), relativa a maior covariancia
static double cov_gap(const GenericMarket& p, const GenericMarket& q) {
    double gap = 0.0, big = 0.0, gx = 0.0, bx = 0.0;
    for (std::size_t a = 0; a < 2; ++a)
        for (std::size_t d = 1; d < p.curves[a].f0.size(); d += 5) {
            gx = std::max(gx, std::fabs(cov(p, a, d, -1, 0) - cov(q, a, d, -1, 0))), bx = std::max(bx, std::fabs(cov(p, a, d, -1, 0)));
            for (int b = 0; b < 2; ++b)
                for (std::size_t e = 1; e < p.curves[a].f0.size(); e += 5)
                    gap = std::max(gap, std::fabs(cov(p, a, d, b, e) - cov(q, a, d, b, e))), big = std::max(big, std::fabs(cov(p, a, d, b, e)));
        }
    return std::max(gap / big, gx / bx);
}

int main() {
    sample::Size z;
    z.years = 10.0;
    const GenericMarket m = sample::market(z);
    const double h = 1.0 / 12.0;

    {  // EPE de um pre x CDI sem cupom contra a formula fechada. D V = N (A X - 1), X = D P(t,T) lognormal
        const double a = 0.15, sigma = 0.02, T = 5.0, N = 1e7, r = 0.145;
        const HullWhiteVol p{{a}, {sigma}, {}, {}};
        const GenericMarket w = with_hull_white(m, "DI", p);
        GenericConfig c;
        c.n_paths = 40000;
        const GenericEngine e(w, {one({fixed_vs_cdi("S", "DI", r, T, N, true, T)})}, {}, c);
        const GenericResult g = e.run();
        double P = 0.0;
        for (std::size_t j = 0; j < 60; ++j) P -= w.curves[w.curve("DI")].f0[j] * h;
        const double F = std::pow(1.0 + r, T) * std::exp(P);
        const qf::xa::ForwardVols v{h, w.curves[w.curve("DI")].vol};
        double worst = 0.0, cont = 0.0;
        for (std::size_t n : {12u, 24u, 36u, 48u}) {
            auto black = [&](double var) {
                const double s = std::sqrt(var), d1 = (std::log(F) + 0.5 * var) / s;
                return N * (F * aad::normal_cdf(d1) - aad::normal_cdf(d1 - s));
            };
            const double t = n * h;
            const double I = (t - 2.0 * (std::exp(-a * (T - t)) - std::exp(-a * T)) / a + (std::exp(-2 * a * (T - t)) - std::exp(-2 * a * T)) / (2 * a)) / (a * a);
            const double exact = black(qf::xa::hjm_discounted_bond_logvar(v, n, 60));
            std::size_t k = 0;
            while (std::fabs(g.t[k] - t) > 1e-9) ++k;
            worst = std::max(worst, std::fabs(g.sets[0].epe[k] / exact - 1.0));
            cont = std::max(cont, std::fabs(exact / black(sigma * sigma * I) - 1.0));
        }
        check(worst < 0.02 && cont < 0.03, fmt("EPE do motor = formula de Hull-White na grade (%.2f%%); a grade mensal difere do modelo continuo em %.2f%%", 100 * worst, 100 * cont));
    }

    // um mercado que JA e Hull-White de 3 e 2 fatores correlacionados, com correlacao com o cambio
    HullWhiteVol di{{0.03, 0.4, 1.8}, {0.016, 0.012, 0.009}, {1, -0.5, 0.2, -0.5, 1, -0.6, 0.2, -0.6, 1}, {{"USDBRL", {0.4, -0.1, 0.05}}, {"USD#0", {0.2, 0.0, 0.0}}}};
    HullWhiteVol us{{0.05, 0.7}, {0.010, 0.008}, {1, -0.4, -0.4, 1}, {{"USDBRL", {0.1, 0.2}}, {"DI#0", {0.2, 0.0}}, {"DI#1", {-0.1, 0.1}}}};
    const GenericMarket hw = with_hull_white(with_hull_white(m, "DI", di), "USD", us);
    {
        const auto& c = hw.curves[hw.curve("DI")];
        check(c.vol.size() == 3 && std::fabs(hw.corr.rho("DI#0", "DI#1") + 0.5) < 1e-15 && hw.corr.rho("USDBRL", "DI#0") == 0.4 && hw.corr.rho("DI#1", "USD#1") == 0.1 &&
              hw.corr.rho("EQ1", "USDBRL") == m.corr.rho("EQ1", "USDBRL"), "correlacoes novas no lugar certo; as outras nao mudam");
    }
    {  // o mesmo mercado escrito como PCA (fatores independentes): o ajuste devolve a, sigma e as correlacoes
        const std::vector<double> L = qf::xa::cholesky(di.corr, 3);
        GenericMarket pca = hw;
        auto& c = pca.curves[pca.curve("DI")];
        const auto rows = c.vol;
        for (std::size_t k = 0; k < 3; ++k)
            for (std::size_t d = 0; d < rows[0].size(); ++d) {
                c.vol[k][d] = 0.0;
                for (std::size_t j = 0; j < 3; ++j) c.vol[k][d] += L[j * 3 + k] * rows[j][d];
            }
        std::vector<std::string> names;
        for (const auto& [n, i] : hw.corr.index()) names.push_back(n);
        std::vector<double> R;
        auto own = [](const std::string& n) { return n.rfind("DI#", 0) == 0 ? n[3] - '0' : -1; };
        auto cross = [&](int k, const std::string& n) {  // L^-1 rho
            double y[3];
            for (int i = 0; i < 3; ++i) {
                y[i] = hw.corr.rho("DI#" + std::to_string(i), n);
                for (int j = 0; j < i; ++j) y[i] -= L[i * 3 + j] * y[j];
                y[i] /= L[i * 3 + i];
            }
            return y[k];
        };
        for (const auto& x : names)
            for (const auto& y : names) R.push_back(x == y ? 1.0 : own(x) >= 0 && own(y) >= 0 ? 0.0 : own(x) >= 0 ? cross(own(x), y) : own(y) >= 0 ? cross(own(y), x) : hw.corr.rho(x, y));
        pca.corr = CorrelationData(names, R);
        const HullWhiteVol f = fit_hull_white(pca, "DI", 3, di.a), s = fit_hull_white(pca, "DI", 3);
        double g = 0.0;
        for (std::size_t i = 0; i < 3; ++i) {
            g = std::max({g, std::fabs(f.sigma[i] / di.sigma[i] - 1.0), std::fabs(f.cross.at("USDBRL")[i] - di.cross["USDBRL"][i])});
            for (std::size_t j = 0; j < 3; ++j) g = std::max(g, std::fabs(f.rho(i, j) - di.rho(i, j)));
        }
        check(g < 1e-9 && cov_gap(pca, hw) < 1e-12, fmt("PCA de um Hull-White: com as reversoes dadas, sigma e correlacoes voltam iguais (%.0e)", g));
        const double gap = cov_gap(pca, with_hull_white(pca, "DI", s));
        check(s.rel_err < 2e-3 && gap < 5e-3 && std::fabs(s.var_ratio - 1.0) < 2e-3, fmt("procurando as reversoes: erro %.1e na matriz, %.1e nas covariancias", s.rel_err, gap) + fmt(" (a = %.3f, %.3f, %.3f)", s.a[0], s.a[1], s.a[2]));
        // e o preco: a fatoracao foi a de Cholesky, entao os dois mercados andam nos mesmos caminhos
        GenericConfig c2;
        c2.n_paths = 2000;
        c2.own.hazard = flat_curve(0.01);
        const auto book = one({fixed_vs_cdi("A", "DI", 0.145, 5.0, 1e7, true), foreign_vs_cdi("B", "DI", "USDBRL", 0.04, 4.0, 1e7 / 5.4, 1e7, true)});
        const GenericResult u = GenericEngine(pca, {book}, {}, c2).run(), v = GenericEngine(hw, {book}, {}, c2).run();
        const double gap2 = std::max(std::fabs(u.cva / v.cva - 1.0), std::fabs(u.dva / v.dva - 1.0));
        check(u.dva != 0.0 && gap2 < 1e-10, fmt("CVA e DVA na forma PCA = na forma Hull-White (%.0e)", gap2));
    }
    {  // 1 fator: preserva a vol total media, e a correlacao e a do nivel
        const HullWhiteVol f = fit_hull_white(m, "DI", 1);
        check(f.factors() == 1 && std::fabs(f.var_ratio - 1.0) < 0.05 && f.cross.at("USDBRL")[0] > 0.1, fmt("1 fator: %.1f%% da variancia total, erro de %.1f%% na vol", 100 * f.var_ratio, 100 * f.rel_err));
        double last = 1.0;
        bool down = true;
        for (std::size_t J : {2u, 3u}) {
            const double e = fit_hull_white(m, "DI", J).rel_err;
            down = down && e < last, last = e;
        }
        std::map<std::string, HullWhiteVol> used;
        const GenericMarket all = hull_white_market(m, 3, &used);
        check(down && used.size() == 2 && used.at("USD").factors() == 2 && all.curves[all.curve("DI")].vol.size() == 3 && cov_gap(m, all) < 0.10, fmt("todas as curvas: erro de %.1f%% com 3 fatores, covariancias a %.1f%%", 100 * last, 100 * cov_gap(m, all)));
    }
    {  // prazo do ajuste: melhor na frente, e a matriz continua inteira
        const HullWhiteVol p = fit_hull_white(m, "DI", 2, {}, 4.0), q = fit_hull_white(m, "DI", 2);
        auto front = [&](const HullWhiteVol& x) {
            const GenericMarket w = with_hull_white(m, "DI", x);
            double s = 0.0, t = 0.0;
            for (std::size_t d = 1; d <= 48; ++d)
                for (std::size_t e = 1; e <= 48; ++e) s += std::pow(cov(w, 0, d, 0, e) - cov(m, 0, d, 0, e), 2), t += std::pow(cov(m, 0, d, 0, e), 2);
            return std::sqrt(s / t);
        };
        check(front(p) < front(q) && with_hull_white(m, "DI", p).curves[0].vol[0].size() == m.curves[0].vol[0].size(), fmt("ajuste ate 4 anos: covariancias ate 4 anos com erro de %.1f%%, contra %.1f%% usando todos os tenors", 100 * front(p), 100 * front(q)));
    }
    {  // vega nos parametros = bump que refaz a matriz
        const auto book = one({fixed_vs_cdi("A", "DI", 0.145, 5.0, 1e7, true), foreign_vs_cdi("B", "DI", "USDBRL", 0.04, 4.0, 1e7 / 5.4, 1e7, true)});
        double worst = 0.0;
        for (bool flat : {false, true}) {
            HullWhiteVol p = di;
            if (flat) p.a[0] = 0.0;  // Ho-Lee
            GenericConfig c;
            c.n_paths = 256, c.vega = true;
            c.own.hazard = flat_curve(0.01);
            auto run = [&](const HullWhiteVol& q, SensMode s) { return GenericEngine(with_hull_white(hw, "DI", q), {book}, {}, c).run(s); };
            const GenericResult r = run(p, SensMode::Hybrid);
            const std::size_t k = hw.curve("DI");
            const HullWhiteVega vc = hull_white_vega(r.vcva.curve[k], p, h), vf = hull_white_vega(r.vfva.curve[k], p, h);
            for (std::size_t j = 0; j < 3; ++j)
                for (bool speed : {false, true}) {
                    HullWhiteVol up = p, dn = p;
                    const double eps = speed ? 1e-5 : 1e-7;
                    (speed ? up.a : up.sigma)[j] += eps, (speed ? dn.a : dn.sigma)[j] -= eps;
                    double width = 2.0 * eps;
                    if (speed && flat && j == 0) dn = p, width = eps;  // a < 0 e recusado: um lado so
                    const GenericResult a = run(up, SensMode::None), b = run(dn, SensMode::None);
                    const double gc = (speed ? vc.a : vc.sigma)[j], gf = (speed ? vf.a : vf.sigma)[j];
                    const double tol = speed && flat && j == 0 ? 50.0 : 1.0;  // diferenca de um lado: erro de 1a ordem
                    worst = std::max({worst, std::fabs((a.cva - b.cva) / width / gc - 1.0) / tol, std::fabs((a.fva - b.fva) / width / gf - 1.0) / tol});
                }
        }
        check(worst < 1e-5, fmt("vega em a e sigma (CVA e FVA) = bump que refaz a matriz (%.0e)", worst));
    }
    check(throws([&] { fit_hull_white(m, "USD", 3); }, "nao mais que os 2") && throws([&] { fit_hull_white(m, "NTNB", 1); }, "derivada") &&
          throws([&] { with_hull_white(m, "DI", {{-0.1}, {0.01}, {}, {}}); }, "a >= 0") && throws([&] { with_hull_white(m, "DI", {{0.1}, {0.01}, {}, {{"XX", {0.1}}}}); }, "desconhecido") &&
          throws([&] { with_hull_white(m, "DI", {{0.1, 0.2}, {0.01}, {}, {}}); }, "tamanhos"), "entrada invalida recusada");
    std::printf("\n%s (%d falhas)\n", g_failures ? "HA FALHAS" : "TUDO OK", g_failures);
    return g_failures != 0;
}
