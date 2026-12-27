// CDS de um nome (cds.hpp; docs/conceitos/cds.md)
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "qf/xasset/cds.hpp"
#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/generic_mc_sample.hpp"
#include "qf/xasset/wwr.hpp"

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
static CreditName name(const std::string& n, const std::string& ccy, double level, double vol) {
    CreditName c;
    c.name = n, c.currency = ccy, c.vol = vol;
    c.quotes = {{1, 0.7 * level}, {3, 0.9 * level}, {5, level}};  // inventados
    c.corr = {{"USDBRL", 0.5}, {"DI#0", 0.3}};
    return c;
}

// CIR++ com a mesma curva, vol inicial e reversão; juros parados. E[ D S V+ ] e E[ D S V- ] em cada mes
static void cir(const GenericMarket& m, const std::string& ref, double spread, int days, double vol, double kappa, std::size_t paths, std::vector<double>& up, std::vector<double>& dn) {
    const auto& h = m.curves[m.curve(ref)].f0;
    const auto& r = m.curves[m.curve("DI")].f0;
    const double LGD = 1.0 - m.credits.at(ref).recovery;
    qf::xa::IntensitySpec s;
    s.kappa = kappa, s.y0 = 0.98 * h[0], s.theta = 0.9 * h[0], s.sigma = vol * h[0] / std::sqrt(s.y0);
    const std::size_t n = days / 21, sub = 20;
    const auto c = qf::xa::intensity_log_expectation(s, 1.0 / 12, n);
    const double g = std::sqrt(kappa * kappa + 2 * s.sigma * s.sigma);
    std::vector<double> lnA(n + 1), B(n + 1), cumh(n + 1), cumr(n + 1);
    for (std::size_t i = 0; i <= n; ++i) {
        const double t = i / 12.0, e = std::expm1(g * t), den = (g + kappa) * e + 2 * g;
        B[i] = 2 * e / den, lnA[i] = 2 * kappa * s.theta / (s.sigma * s.sigma) * std::log(2 * g * std::exp(0.5 * (kappa + g) * t) / den);
        cumh[i] = curve_integral(h, t), cumr[i] = curve_integral(r, t);
    }
    up.assign(n, 0.0), dn.assign(n, 0.0);
    const auto per = cds_periods(days);
    const qf::PathRng rng(7);
    std::vector<double> z(n * sub);
    for (std::size_t p = 0; p < paths; ++p) {
        rng.gaussians(p, z);
        double y = s.y0, I = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            auto S = [&](std::size_t j) {  // sobrevivencia de t_i a t_j: CIR + deslocamento que devolve a curva
                return std::exp(lnA[j - i] - B[j - i] * std::max(y, 0.0) - (cumh[j] + c[j]) + (cumh[i] + c[i]));
            };
            double v = 0.0;
            for (const auto& q : per) {
                const std::size_t e = std::lround(12 * q.end), b = e - 1;
                if (e <= i) continue;
                const double Se = S(e), P = std::exp(cumr[i] - cumr[e]);
                v += P * ((LGD - spread * q.accrued) * (S(std::max(b, i)) - Se) - spread * q.premium * Se);
            }
            const double w = std::exp(-cumr[i] - I - cumh[i] - c[i]) / paths;
            up[i] += w * std::max(v, 0.0), dn[i] += w * std::max(-v, 0.0);
            for (std::size_t k = 0; k < sub; ++k) {
                const double dt = 1.0 / 12 / sub, yp = std::max(y, 0.0);
                y += kappa * (s.theta - yp) * dt + s.sigma * std::sqrt(yp * dt) * z[i * sub + k];
                I += 0.5 * (yp + std::max(y, 0.0)) * dt;
            }
        }
    }
}

static int run() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    sample::Size z;
    z.years = 6.0;
    const GenericMarket m0 = sample::market(z);
    GenericMarket m = add_reference(add_reference(m0, name("REF_USD", "USD", 0.03, 0.6)), name("REF_BRL", "DI", 0.02, 0.6));
    const std::size_t x = m.scalar("USDBRL"), hu = m.curve("REF_USD"), hb = m.curve("REF_BRL"), di = m.curve("DI"), us = m.curve("USD");
    const double fx = m.scalars[x].S0;
    const int D = 5 * 252;
    GenericConfig cfg;
    cfg.n_paths = 64, cfg.event_nodes = cfg.stable_draws = true, cfg.pfe = false, cfg.own.hazard = flat_curve(0.015);
    auto one = [](std::vector<GenericTrade> t) {
        GenericNettingSet n;
        n.id = "NS", n.trades = std::move(t), n.hazard = StepCurve{{1}, {0.03, 0.05}};
        return n;
    };
    const double par_u = cds_legs(m, "REF_USD", D).par(), par_b = cds_legs(m, "REF_BRL", D).par();
    {  // calibracao e preco de hoje
        double worst = 0.0;
        for (const auto& q : name("", "", 0.03, 0).quotes) worst = std::max(worst, std::fabs(cds_legs(m, "REF_USD", int(252 * q.years)).par() / q.spread - 1));
        check(worst < 1e-10, fmt("a curva de hazard devolve os spreads cotados (%.0e)", worst));
        const auto l = cds_legs(m, "REF_USD", 1000);
        const double v = GenericEngine(m, {one({cds_on("c", m, "REF_USD", 1e7, 0.02, 1000)})}, {}, cfg).dump_path(0).mtm[0], w = 1e7 * fx * (l.protection - 0.02 * l.annuity);
        check(std::fabs(v / w - 1) < 1e-12, fmt("motor = conta direta, prazo quebrado e em dolar (R$ %.0f)", v));
        const double tri = curve_integral(m.curves[hb].f0, 5.0) / 5.0 * 0.6;
        check(std::fabs(par_b / tri - 1) < 0.10, fmt("regra de bolso: spread de %.0f bp perto de hazard x (1 - rec) = %.0f bp", 1e4 * par_b, 1e4 * tri));
        double gap = 0.0;
        const auto a = GenericEngine(m0, {one({forward_on("n", "DI", "USDBRL", 1.02 * fx, 2, 2, 1e6)})}, {}, cfg).run(), b = GenericEngine(m, {one({forward_on("n", "DI", "USDBRL", 1.02 * fx, 2, 2, 1e6)})}, {}, cfg).run();
        gap = std::fabs(a.cva - b.cva);
        check(gap == 0.0, "juntar referencias ao mercado nao muda os cenarios dos outros trades");
    }
    // cenario por cenario, com um apreçador escrito aqui: V do CDS (em R$, viva), sobrevivencia, desconto e NDF
    const auto periods = cds_periods(D);
    struct Row { double D, S, V, X; };
    auto scenario = [&](const GenericEngine& e, std::size_t h, std::size_t c, double N, double spread, double LGD, bool fgn, std::size_t p) {
        std::vector<Row> o;
        double I = 0.0;
        e.observe_scenario(p, [&](const GenericEngine::MarketView& v) {
            const int d = e.nodes()[v.node];
            double V = 0.0;
            for (const auto& q : periods) {
                const int s = int(std::lround(252 * q.start)), t = int(std::lround(252 * q.end));
                if (t <= d) continue;
                const double Se = v.bond(h, t), P = v.bond(c, t);
                V += N * P * ((LGD - spread * q.accrued) * ((s > d ? v.bond(h, s) : 1.0) - Se) - spread * q.premium * Se);
            }
            const double X = v.spot(x);
            o.push_back({std::exp(-v.log_b), std::exp(-I), V * (fgn ? X : 1.0), X});
            I += (*v.f)[h][d / 21] * (d % 21 ? 0.0 : 1.0 / 12);
        });
        return o;
    };
    {  // martingal: valor hoje = E[ o que foi pago ] + E[ D S V(t) ]
        GenericConfig q = cfg;
        q.n_paths = 10000;
        const double spread = 0.02, LGD = 0.6;
        // Sem correlacao entre hazard e juros nao sobra nada. Com ela sobra a convexidade de um mes: quem vive em s e pago em e
        GenericMarket apart = m0;
        for (auto n : {name("REF_USD", "USD", 0.03, 0.6), name("REF_BRL", "DI", 0.02, 0.6)}) {
            for (const auto& [f, i] : m0.corr.index()) if (f.find('#') != std::string::npos) n.corr[f] = 0.0;
            apart = add_reference(apart, n);
        }
        for (bool linked : {false, true}) {
        double worst = 0.0, bp = 0.0;
        for (bool usd : {true, false}) {
            const std::size_t h = usd ? hu : hb, c = usd ? us : di;
            const GenericEngine e(linked ? m : apart, {one({cds_on("c", m, usd ? "REF_USD" : "REF_BRL", 1.0, spread, D)})}, {}, q);
            std::vector<double> sum(61), sq(61);
            for (std::size_t p = 0; p < q.n_paths; p += 2) {
                std::vector<Row> r[2] = {scenario(e, h, c, 1.0, spread, LGD, usd, p), scenario(e, h, c, 1.0, spread, LGD, usd, p + 1)};
                double paid[2] = {0, 0};
                for (int i = 0; i < 60; ++i) {
                    double y = 0.0;
                    for (int k = 0; k < 2; ++k) {
                        const auto& a = r[k];
                        if (i) {
                            const auto& w = periods[i - 1];
                            paid[k] += a[i].D * (usd ? a[i].X : 1.0) * ((LGD - spread * w.accrued) * (a[i - 1].S - a[i].S) - spread * w.premium * a[i].S);
                        }
                        y += 0.5 * (paid[k] + a[i].D * a[i].S * a[i].V);
                    }
                    sum[i] += y, sq[i] += y * y;
                }
            }
            const double n = q.n_paths / 2.0, v0 = sum[0] / n;
            for (int i = 1; i < 60; ++i) {
                const double mean = sum[i] / n, se = std::sqrt((sq[i] / n - mean * mean) / n);
                worst = std::max(worst, std::fabs(mean - v0) - 3 * se), bp = std::max(bp, std::fabs(mean - v0));
            }
        }
        check(worst < (linked ? 5e-4 : 5e-5), fmt(linked ? "idem com hazard correlacionada aos juros: sobra a convexidade de um mes (%.2f bp do notional; fora o ruido, %.2f)" : "nada se perde: pago + valor futuro = valor de hoje, com hazard, juros e cambio simulados (%.2f bp do notional; fora o ruido, %.2f)", 1e4 * bp, 1e4 * std::max(worst, 0.0)));
        }
    }
    {  // o CVA inteiro refeito: referencia viva, quebrando junto e ja quebrada, com um NDF no mesmo netting set
        GenericConfig q = cfg;
        q.n_paths = 400;
        const double N = 1e6, K = 1.02 * fx, joint = 0.3, T = 3.0;
        const auto s = one({cds_on("c", m, "REF_USD", N, par_u, D, joint), forward_on("n", "DI", "USDBRL", K, T, T, 1e6)});
        const GenericEngine e(m, {s}, {}, q);
        const auto r = e.run();
        const auto w = xva_weights(r.t, XvaCurves{{s.hazard}, {s.lgd}, q.own, {}});
        double cva = 0.0, dva = 0.0;
        for (std::size_t p = 0; p < q.n_paths; ++p) {
            std::vector<double> ndf;
            e.observe_scenario(p, [&](const GenericEngine::MarketView& v) { const int d = e.nodes()[v.node]; ndf.push_back(d < 756 ? 1e6 * (v.spot(x) * v.bond(us, 756) - K * v.bond(di, 756)) : 0.0); });
            const auto a = scenario(e, hu, us, N, par_u, 0.6, true, p);
            for (std::size_t i = 0; i < 60; ++i) {
                const double alive = a[i].S * std::exp(joint * s.hazard.integral(i / 12.0)), D0 = a[i].D / q.n_paths, pay = 0.6 * N * a[i].X;
                auto P = [](double v) { return std::max(v, 0.0); };
                cva += D0 * w.cva[i] * (alive * ((1 - joint) * P(a[i].V + ndf[i]) + joint * P(pay + ndf[i])) + (1 - alive) * P(ndf[i]));
                dva += D0 * w.dva[i] * (alive * P(-a[i].V - ndf[i]) + (1 - alive) * P(-ndf[i]));
            }
        }
        check(std::fabs(r.cva / cva - 1) < 1e-9 && std::fabs(r.dva / dva - 1) < 1e-9, fmt("CVA e DVA = conta refeita com os tres estados da referencia (%.0e; CVA R$ %.0f)", std::fabs(r.cva / cva - 1), r.cva));
    }
    {  // quanto pesa cada peca
        GenericConfig q = cfg;
        q.n_paths = 20000;
        GenericMarket still = m;
        for (std::size_t c : {hu, hb}) std::fill(still.curves[c].vol[0].begin(), still.curves[c].vol[0].end(), 0.0);
        auto cva = [&](const GenericMarket& k, bool buy, double joint, bool csa) {
            auto s = one({cds_on("c", m, "REF_USD", buy ? 1e7 : -1e7, par_u, D, joint)});
            if (csa) s.csa = sample::csa(sample::CsaKind::Threshold, 0.0);
            return GenericEngine(k, {s}, {}, q).run().cva;
        };
        const double a = cva(still, true, 0, false), b = cva(m, true, 0, false), c = cva(m, true, 0.2, false), d = cva(m, true, 0, true), f = cva(m, true, 0.2, true), g = cva(m, false, 0, false), h = cva(m, false, 0.2, false);
        std::printf("        CVA de um CDS de 5 anos, US$ 10 mi, a mercado (R$ mil)     sem CSA      com CSA\n");
        std::printf("          compra, hazard da referencia parada                     %8.1f\n          compra, hazard estocastica                              %8.1f     %8.1f\n", a / 1e3, b / 1e3, d / 1e3);
        std::printf("          compra, e 20%% dos defaults do cliente levam a referencia %7.1f     %8.1f\n          venda, hazard estocastica                               %8.1f\n          venda, idem com os 20%%                                  %8.1f\n", c / 1e3, f / 1e3, g / 1e3, h / 1e3);
        check(b > 2 * a && c > 2 * b && f > 5 * d && h < g, "hazard parada esconde a exposicao; o default conjunto domina na compra, ate com CSA, e alivia na venda");
    }
    {  // hazard gaussiana contra CIR++, que nunca fica negativa
        GenericMarket k = add_reference(m0, [] { CreditName c; c.name = "R", c.currency = "DI", c.vol = 0.6, c.reversion = 0.2, c.quotes = {{5, 0.02}}; return c; }());
        for (auto& c : k.curves) if (c.name == "DI") for (auto& r : c.vol) std::fill(r.begin(), r.end(), 0.0);
        const double par = cds_legs(k, "R", D).par();
        GenericConfig q = cfg;
        q.n_paths = 40000;
        std::vector<double> up, dn;
        cir(k, "R", par, D, 0.6, 0.2, 40000, up, dn);
        const auto r = GenericEngine(k, {one({cds_on("c", k, "R", 1.0, par, D)})}, {}, q).run();
        double gb = 0.0, cb = 0.0, gs = 0.0, cs = 0.0;
        for (int i = 0; i < 60; ++i) gb += r.sets[0].epe[i] / 60, cb += up[i] / 60, gs += r.sets[0].ene[i] / 60, cs += dn[i] / 60;
        std::printf("        exposicao media, bp do notional: quem compra %.1f (CIR++ %.1f), quem vende %.1f (CIR++ %.1f)\n", 1e4 * gb, 1e4 * cb, 1e4 * gs, 1e4 * cs);
        check(std::fabs(gb / cb - 1) < 0.15 && std::fabs(gs / cs - 1) < 0.15, fmt("hazard gaussiana x CIR++, vol de 60%%: exposicao media %+.1f%% na compra e %+.1f%% na venda", 100 * (gb / cb - 1), 100 * (gs / cs - 1)));
    }
    {  // sensibilidades
        const std::vector<GenericTrade> t{cds_on("a", m, "REF_USD", 1e6, 0.025, D, 0.3), cds_on("b", m, "REF_USD", -4e5, 0.03, 700, 0.3), cds_on("c", m, "REF_BRL", -5e6, 0.02, 756, 0.1), forward_on("n", "DI", "USDBRL", 1.01 * fx, 2, 2, 1e6)};
        for (int kind = 0; kind < 4; ++kind) {
            auto s = one(t);
            GenericConfig q = cfg;
            q.vega = true;
            if (kind == 1 || kind == 2) s.csa = sample::csa(kind == 1 ? sample::CsaKind::Threshold : sample::CsaKind::Mta, 0.1);
            if (kind == 2) q.mta_smooth = 0.3;
            if (kind == 3) s.fx_jump = FxJump{"USDBRL", 0.2};
            const GenericEngine e(m, {s}, {}, q);
            const auto h = e.run(SensMode::Hybrid), f = e.run(SensMode::FullTape);
            double gap = 0.0;
            for (auto [a, b] : {std::pair{&h.dcva, &f.dcva}, {&h.ddva, &f.ddva}, {&h.dfva, &f.dfva}, {&h.dcolva, &f.dcolva}}) {
                double d = 0.0, n = 1e-6;
                for (std::size_t c = 0; c < a->curve.size(); ++c) for (std::size_t j = 0; j < a->curve[c].size(); ++j) d += std::fabs(a->curve[c][j] - b->curve[c][j]), n += std::fabs(b->curve[c][j]);
                gap = std::max({gap, d / n, std::fabs(a->scalar[x] - b->scalar[x]) / (std::fabs(b->scalar[x]) + 1e-6)});
            }
            for (auto [a, b] : {std::pair{&h.vcva, &f.vcva}, {&h.vfva, &f.vfva}}) {
                double d = 0.0, n = 1e-6;
                for (std::size_t c = 0; c < a->curve.size(); ++c) for (std::size_t k = 0; k < a->curve[c].size(); ++k) for (std::size_t j = 0; j < a->curve[c][k].size(); ++j) d += std::fabs(a->curve[c][k][j] - b->curve[c][k][j]), n += std::fabs(b->curve[c][k][j]);
                gap = std::max({gap, d / n, std::fabs(a->scalar[x] / b->scalar[x] - 1)});
            }
            const char* label[] = {"sem CSA", "CSA com threshold", "CSA com MTA", "salto do dolar"};
            if (kind == 2) {  // com o termo de fronteira, o bump de um cenario nao serve de juiz
                check(gap < 1e-8, std::string(label[kind]) + fmt(": hibrido = fita, deltas e vegas de tudo (%.0e)", gap));
                continue;
            }
            double bp = 0.0, bv = 0.0;
            for (std::size_t c : {di, us, hu, hb}) {
                State d = e.zero_state();
                for (std::size_t j = 0; j < d.curve[c].size(); ++j) d.curve[c][j] = 1.0 + 0.1 * double(j % 3);
                bp = std::max(bp, std::fabs(bump(e, d, 1e-7).dcva / dot(h.dcva, d) - 1));
                VolState v = GenericEngine::vols_of(m);
                for (auto& a : v.curve) for (auto& b : a) std::fill(b.begin(), b.end(), 0.0);
                for (auto& a : v.scalar) a = 0.0;
                for (auto& a : v.sigma) std::fill(a.begin(), a.end(), 0.0);
                for (std::size_t j = 1; j < v.curve[c][0].size(); ++j) v.curve[c][0][j] = 1.0;
                bv = std::max(bv, std::fabs(bump_vol(e, v, 1e-7).dcva / dot(h.vcva, v) - 1));
            }
            check(gap < 1e-8 && bp < 1e-3 && bv < 1e-3, std::string(label[kind]) + fmt(": hibrido = fita (%.0e) = bump de juros e hazards (%.0e) e das vols (%.0e)", gap, bp, bv));
        }
    }
    {  // recusas
        auto refused = [&](GenericTrade t, GenericConfig q) { try { GenericEngine(m, {one({t})}, {}, q); return false; } catch (const std::invalid_argument&) { return true; } };
        const auto ok = cds_on("c", m, "REF_USD", 1e6, 0.02, D, 0.2);
        auto a = ok, b = ok, c = ok, d = ok;
        GenericConfig port = cfg;
        port.funding = FundingScope::Portfolio;
        a.reference->joint = 1.5, b.reference->curve = "USD", c.reference.reset(), d.extinguisher = Extinguisher{};
        check(!refused(ok, cfg) && refused(a, cfg) && refused(b, cfg) && refused(c, cfg) && refused(d, cfg) && refused(ok, port), "recusas: joint fora de 0 a 1, curva que nao e hazard, sem referencia, com extinguisher, funding por carteira");
        bool bad = false;
        try { auto n = name("X", "USD", 0.02, 0.5); n.corr = {{"USDBRL", 0.95}, {"DI#0", -0.9}}; add_reference(m0, n); } catch (const std::invalid_argument&) { bad = true; }
        check(bad, "recusa: correlacoes impossiveis juntas");
    }
    {  // um dia depois
        const auto t = cds_on("c", m, "REF_BRL", 1e7, par_b, D, 0.1);
        const auto u = age(t, 1, m, m);
        const double v = GenericEngine(m, {one({*u})}, {}, cfg).dump_path(0).mtm[0], w = GenericEngine(m, {one({cds_on("c", m, "REF_BRL", 1e7, par_b, D - 1, 0.1)})}, {}, cfg).dump_path(0).mtm[0];
        check(std::fabs(v - w) < 1e7 * par_b / 252 * 1.1, fmt("envelhecer um dia muda o valor em ate um dia de premio (R$ %.0f)", std::fabs(v - w)));
    }
    std::printf("\n%s\n", g_failures ? (std::to_string(g_failures) + " FALHA(S)").c_str() : "TUDO OK");
    return g_failures != 0;
}
int main() try { return run(); } catch (const std::exception& e) {
    std::printf("[FALHOU] excecao: %s\n", e.what());
    return 1;
}
