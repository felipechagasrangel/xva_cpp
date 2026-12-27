// Smile: smile.hpp. Superficie, preco por strike, composite, sensibilidades e explain
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>

#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/hjm_calibration.hpp"
#include "qf/xasset/smile.hpp"

using namespace qf::xa::gmc;

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "[ OK  ]" : "[FALHOU]", what.c_str());
    if (!ok) ++g_failures;
}
static std::string fmt(const char* f, double a, double b = 0.0, double c = 0.0, double d = 0.0) {
    char s[256];
    std::snprintf(s, sizeof s, f, a, b, c, d);
    return s;
}
static bool throws(const std::function<void()>& f, const char* part) {
    try { f(); } catch (const std::exception& e) { return std::string(e.what()).find(part) != std::string::npos; }
    return false;
}
static const std::string FX = "USDBRL", OIL = "BRENTBRL";
static double black(double F, double K, double sd, bool call = true) {
    const double w = call ? 1.0 : -1.0, d = std::log(F / K) / sd + 0.5 * sd;
    return w * (F * aad::normal_cdf(w * d) - K * aad::normal_cdf(w * (d - sd)));
}
static GenericNettingSet one(std::vector<GenericTrade> t) {
    GenericNettingSet n;
    n.id = "NS", n.trades = std::move(t), n.hazard = StepCurve{{1, 3}, {0.03, 0.04, 0.05}}, n.lgd = 0.6;
    return n;
}

int main(int argc, char** argv) try {
    const std::string data = argc > 1 ? argv[1] : "data", tmp = argc > 2 ? argv[2] : "out/smile";
    std::filesystem::create_directories(tmp);
    sample::Size z;
    z.years = 4.0;
    const GenericMarket plain = add_commodities(sample::market(z), data + "/commodities_ilustrativo.csv");
    const SmileQuotes quotes = read_smiles(data + "/smile_ilustrativo.csv");
    const GenericMarket m = add_smiles(plain, quotes);
    GenericConfig cfg;
    cfg.n_paths = 64, cfg.event_nodes = true, cfg.own.hazard = StepCurve{{}, {0.015}};
    auto mtm = [&](const GenericMarket& k, const GenericTrade& t) { return GenericEngine(k, {one({t})}, {}, cfg).dump_path(0).mtm[0]; };
    auto P = [&](double T) { return std::exp(-zero_rate(m, "DI", T) * T); };
    auto vol = [&](const char* s) { return m.scalars[m.scalar(s)].vol; };
    auto deal = [&](CommodityPay pay, CommodityFx fx, double K, double T, int days = 0, bool last = false) {
        CommodityDeal d;
        d.pair = OIL, d.pay = pay, d.fx = fx, d.K = K, d.t_fix = d.T_pay = T, d.quantity = 1e4, d.final_ptax = last;
        if (days) d.average = daily_average(T, days);
        if (fx == CommodityFx::Quanto) d.fixed_fx = 5.5;
        return d;
    };
    using CF = CommodityFx;
    using CP = CommodityPay;

    {  // superficie
        double worst = 0.0;
        for (const auto& [asset, q] : quotes)
            for (const auto& x : q) {
                const double F = smile_forward(m, asset, x.years), sd = x.vol * std::sqrt(x.years), K = F * std::exp(0.5 * sd * sd - sd * qf::inverse_normal(x.key / 100));
                const auto& s = m.smiles.at(asset);
                worst = std::max({worst, std::fabs(aad::normal_cdf(std::log(F / K) / sd + 0.5 * sd) - x.key / 100), std::fabs(s.ratio(K, x.years) * s.atm(x.years) - x.vol), std::fabs(s.ratio(F, x.years) - 1.0)});
            }
        check(worst < 1e-12, fmt("cada cotacao volta: delta -> strike -> a mesma vol; razao 1 no forward (%.0e)", worst));
        const auto& s = m.smiles.at(FX);
        check(s.ratio(8.0, 1.0) > 1.05 && s.ratio(4.6, 1.0) < 1.0 && s.ratio(1e3, 1.0) == s.ratio(1e4, 1.0), "o smile do dolar sobe para o lado da call, e fica constante depois do ultimo ponto");
        const double w = std::pow(s.ratio(6.5, 1.5) * s.atm(1.5), 2) * 1.5, a = std::pow(s.ratio(6.5, 1.0) * s.atm(1.0), 2), b = std::pow(s.ratio(6.5, 2.0) * s.atm(2.0), 2) * 2.0;
        check(w > a && w < b, "prazo entre duas cotacoes: variancia entre as duas");
        auto refuse = [&](const std::string& body, const char* part) {
            const std::string f = tmp + "/ruim.csv";
            std::ofstream(f) << "ativo,anos,tipo,chave,vol\n" << body;
            return throws([&] { add_smiles(plain, read_smiles(f)); }, part);
        };
        check(refuse("USDBRL,1,delta,25,18\n", "em decimal") && refuse("USDBRL,1,delta,125,0.18\n", "invalida") && refuse("USDBRL,1,put,25,0.18\n", "invalida") && refuse("", "vazio") &&
                  refuse("USDBRL,1,delta,25,0.18\nUSDBRL,1,delta,50,0.16\n", "3 pontos") && refuse("USDBRL,1,strike,7,0.18\nUSDBRL,1,strike,8,0.16\nUSDBRL,1,strike,9,0.16\n", "dois lados") &&
                  refuse("NADA,1,delta,25,0.18\n", "nao tem esse ativo") && refuse("BRENTBRL,1,delta,25,0.18\n", "em US$") && refuse("USDBRL,1,delta,25,0.18\nUSDBRL,1,delta,25,0.18\n", "repetido") &&
                  refuse("USDBRL,1,strike,5.4,0.16\nUSDBRL,1,strike,6.0,0.50\nUSDBRL,1,strike,6.6,0.16\n", "arbitragem"),
              "arquivo errado ou com arbitragem entre strikes: recusado, com o motivo");
        std::ofstream(tmp + "/k.csv") << "ativo,anos,tipo,chave,vol\nBRENT,1,strike,60,0.40\nBRENT,1,strike,76,0.34\nBRENT,1,strike,95,0.36\n";
        const auto k = add_smiles(plain, read_smiles(tmp + "/k.csv"));
        check(std::fabs(k.smiles.at("BRENT").ratio(60, 1) * k.smiles.at("BRENT").atm(1) - 0.40) < 1e-12, "cotacao por strike, em US$ por barril");
    }
    {  // preco: Black com a vol do strike
        double worst = 0.0;
        const double T = 1.0, N = 1e6;
        const char* assets[] = {"USDBRL", "EQ1"};
        for (const char* a : assets)
            for (double q : {0.8, 0.95, 1.1, 1.3})
                for (bool call : {true, false}) {
                    const double F = smile_forward(m, a, T), K = q * F, sd = model_spot_vol(m, m.scalar(a), T) * m.smiles.at(a).ratio(K, T);  // com a vol dos juros
                    worst = std::max(worst, std::fabs(mtm(m, option_on("t", "DI", a, K, T, N, call)) / (N * P(T) * black(F, K, sd, call)) - 1));
                }
        GenericMarket still = m;
        for (auto& c : still.curves) for (auto& r : c.vol) for (double& v : r) v = 0.0;
        const DollarPrice c = commodity_corr(m, OIL);
        for (double K : {55.0, 76.0, 100.0}) {
            const double F = future_usd(m, OIL, T), X = smile_forward(m, FX, T), sd = c.vol * m.smiles.at("BRENT").ratio(K, T), Fq = F * std::exp(-c.cov * T);
            worst = std::max({worst, std::fabs(mtm(still, commodity_trade("t", deal(CP::Call, CF::Dollar, K, T))) / (1e4 * P(T) * X * black(F, K, sd)) - 1), std::fabs(mtm(still, commodity_trade("t", deal(CP::Call, CF::Quanto, K, T))) / (5.5e4 * P(T) * black(Fq, K, sd)) - 1)});
        }
        check(worst < 1e-10, fmt("dolar, acao, strike em US$ e quanto = Black com a vol do strike (%.0e)", worst));
    }
    std::vector<GenericTrade> all, puts, forwards;  // as formas de opcao, com o termo de cada uma
    {
        const double T = 1.25;
        int id = 0;
        auto add = [&](GenericTrade c, GenericTrade p, GenericTrade f) {
            c.id = "C" + std::to_string(id), p.id = "P" + std::to_string(id), f.id = "F" + std::to_string(id++);
            all.push_back(std::move(c)), puts.push_back(std::move(p)), forwards.push_back(std::move(f));
        };
        for (double K : {5.0, 7.2}) {
            add(option_on("", "DI", FX, K, T, 1e6, true), option_on("", "DI", FX, K, T, 1e6, false), forward_on("", "DI", FX, K, T, T, 1e6));
            const auto w = daily_average(T, 60);
            add(asian_option_on("", "DI", FX, K, w, T, 1e6, true), asian_option_on("", "DI", FX, K, w, T, 1e6, false), asian_forward_on("", "DI", FX, K, w, T, 1e6));
        }
        for (auto [fx, days, last, K] : {std::tuple{CF::Dollar, 0, false, 95.0}, {CF::Quanto, 0, false, 95.0}, {CF::Dollar, 60, true, 60.0}, {CF::Dollar, 60, false, 95.0}, {CF::Quanto, 60, false, 60.0}, {CF::Composite, 0, false, 560.0}, {CF::Composite, 60, false, 560.0}, {CF::Composite, 60, true, 350.0}})
            add(commodity_trade("", deal(CP::Call, fx, K, T, days, last)), commodity_trade("", deal(CP::Put, fx, K, T, days, last)), commodity_trade("", deal(CP::Forward, fx, K, T, days, last)));
    }
    {
        double parity = 0.0, moved = 1e9, same = 0.0;
        GenericMarket flat = plain;
        for (const char* a : {"USDBRL", "BRENT", "BRENTBRL", "EQ1"}) flat.smiles[a] = flat_smile(m, a, {1.0}, 0.2);
        for (std::size_t k = 0; k < all.size(); ++k) {
            const double c = mtm(m, all[k]), p = mtm(m, puts[k]), f = mtm(m, forwards[k]), c0 = mtm(plain, all[k]);
            parity = std::max(parity, std::fabs(c - p - f) / (std::fabs(c) + std::fabs(p)));
            moved = std::min(moved, std::fabs(c / c0 - 1)), same = std::max(same, std::fabs(mtm(flat, all[k]) - c0));
            if (mtm(plain, forwards[k]) != f) parity = 1.0;
        }
        check(parity < 1e-12, fmt("call - put = termo em todas as formas, e o termo nao muda (%.0e)", parity));
        check(moved > 1e-3 && same == 0.0, fmt("o smile muda todas as opcoes (no minimo %.1f%%); smile plano nao muda nem o ultimo digito", 100 * moved));
    }
    {  // composite contra uma conta independente: as duas marginais do smile, ligadas por copula gaussiana, em grade 2D
        const double T = 1.0;
        const DollarPrice c = commodity_corr(m, OIL);
        auto level = [&](const std::string& a, double model) { return [&, a, model](double K) { return model * m.smiles.at(a).ratio(K, T); }; };
        // quantis de ln S / F na medida pedida: `share` pondera pela propria S (a medida em que X e numerario)
        auto quantiles = [&](const std::string& a, double model, bool share, const std::vector<double>& u) {
            const double F = smile_forward(m, a, T);
            const auto v = level(a, model);
            auto C = [&](double K) { return black(F, K, v(K) * std::sqrt(T)); };
            std::vector<double> K, p;
            for (int i = 0; i <= 6000; ++i) {
                const double k = F * std::exp(-2.4 + 4.8 * i / 6000.0), h = 1e-4 * k, dC = (C(k + h) - C(k - h)) / (2 * h);
                K.push_back(k), p.push_back(share ? 1.0 - (C(k) - k * dC) / F : 1.0 + dC);
            }
            std::vector<double> o;
            for (double q : u) {
                const std::size_t i = std::min<std::size_t>(static_cast<std::size_t>(std::lower_bound(p.begin(), p.end(), q) - p.begin()), p.size() - 1);
                o.push_back(i == 0 ? K[0] : K[i - 1] + (K[i] - K[i - 1]) * (q - p[i - 1]) / std::max(p[i] - p[i - 1], 1e-300));
            }
            return o;
        };
        const int n = 500;
        std::vector<double> zz, uu, wt;
        for (int i = 0; i < n; ++i) zz.push_back(-6 + 12.0 * (i + 0.5) / n), wt.push_back(std::exp(-0.5 * zz.back() * zz.back()) * 0.3989422804014327 * 12.0 / n), uu.push_back(aad::normal_cdf(zz.back()));
        const auto x = quantiles(FX, vol("USDBRL"), true, uu);
        const double FC = smile_forward(m, OIL, T), Fc = future_usd(m, OIL, T), FX1 = smile_forward(m, FX, T);
        const std::vector<double> strikes{0.6, 0.75, 0.9, 1.0, 1.15, 1.35, 1.6};
        std::vector<double> sum(strikes.size(), 0.0);
        // c | z: quantis numa grade fina, interpolados
        std::vector<double> gz, gu;
        for (int i = 0; i <= 3000; ++i) gz.push_back(-7.5 + 15.0 * i / 3000), gu.push_back(aad::normal_cdf(gz.back()));
        const auto cq = quantiles("BRENT", c.vol, false, gu);
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j) {
                const double y = c.corr * zz[i] + std::sqrt(1 - c.corr * c.corr) * zz[j], pos = std::clamp((y + 7.5) * 200.0, 0.0, 2999.0);
                const int g = static_cast<int>(pos);
                const double oil = cq[g] + (cq[g + 1] - cq[g]) * (pos - g);
                for (std::size_t k = 0; k < strikes.size(); ++k) sum[k] += wt[i] * wt[j] * std::max(oil - strikes[k] * FC / x[i], 0.0) * FX1;
            }
        double worst = 0.0, without = 0.0;
        std::string line;
        for (std::size_t k = 0; k < strikes.size(); ++k) {
            const double K = strikes[k] * FC, sv = m.scalars[m.scalar(OIL)].vol, r = m.smiles.at(OIL).ratio(K, T);
            double lo = 0.01, hi = 2.0;
            for (int i = 0; i < 80; ++i) (black(FC, K, 0.5 * (lo + hi)) < sum[k] ? lo : hi) = 0.5 * (lo + hi);
            worst = std::max(worst, std::fabs(sv * r - lo)), without = std::max(without, std::fabs(sv - lo));
            line += fmt(" %.0f%%: %.2f x %.2f;", 100 * strikes[k], 100 * sv * r, 100 * lo);
        }
        std::printf("        vol do composite por strike/forward, motor x copula:%s\n", line.c_str());
        check(worst < 0.012 && worst < 0.35 * without && std::fabs(FC / (Fc * FX1) - 1) < 1e-12, fmt("composite: a vol fica a %.2f ponto da conta independente; sem smile, erraria %.2f", 100 * worst, 100 * without));
    }
    {  // media iniciada: o strike do que falta
        auto t = asian_option_on("t", "DI", FX, 5.6, daily_average(0.2, 40), 0.2, 1e6, true);
        auto& a = t.flows[0].average;
        for (int j = 0; j < 40; ++j) a.insert(a.begin(), {-j / 252.0, 1.0, 5.2});
        for (auto& q : a) q.weight = 1.0 / 80;
        const auto p = smile_point(m, t.flows[0]);
        a[0].value = 1e3;
        check(p && std::fabs(p->strike - 6.0) < 1e-12 && !smile_point(m, t.flows[0]), "media iniciada: vale o strike do que falta fixar (5,60 com metade a 5,20 = 6,00); exercicio ja decidido nao usa smile");
        auto f = asian_floating_option_on("t", "DI", FX, 1.0, daily_average(1.0, 20), 1.0, 1e6, true);
        check(!smile_point(m, f.flows[0]) && mtm(m, f) == mtm(plain, f), "strike flutuante: sem smile, porque o strike e a propria media");
    }
    for (int kase = 0; kase < 3; ++kase) {  // sensibilidades
        std::vector<GenericTrade> t = all;
        for (std::size_t k = 0; k < puts.size(); ++k) {
            t.push_back(puts[k]);
            for (auto& f : t.back().flows) f.amount *= -0.7;
        }
        if (kase == 2)
            for (auto& x : t) {
                Extinguisher r;
                r.name = "REF", r.hazard = StepCurve{{1}, {0.05, 0.08}}, r.joint = 0.4, r.recovery = 0.3, r.fx_jump = {FX, 0.3};
                x.extinguisher = r;
            }
        auto n = one(t);
        if (kase == 1) n.csa = sample::csa(sample::CsaKind::Threshold, 0.0);
        GenericConfig q = cfg;
        q.n_paths = 32, q.pfe = false, q.vega = true;
        const GenericEngine e(m, {n}, {}, q);
        const auto h = e.run(SensMode::Hybrid), f = e.run(SensMode::FullTape);
        double gap = 0.0, bump = 0.0;
        for (const char* a : {"USDBRL", "BRENTBRL"}) {
            const std::size_t x = m.scalar(a);
            gap = std::max({gap, std::fabs(h.dcva.scalar[x] / f.dcva.scalar[x] - 1), std::fabs(h.vcva.scalar[x] / f.vcva.scalar[x] - 1), std::fabs(h.dfva.scalar[x] / f.dfva.scalar[x] - 1), std::fabs(h.vfva.scalar[x] / f.vfva.scalar[x] - 1)});
            auto cva = [&](double ds, double dv) { GenericMarket g = m; g.scalars[x].S0 *= 1 + ds, g.scalars[x].vol *= 1 + dv; return GenericEngine(g, {n}, {}, q).run().cva; };
            bump = std::max({bump, std::fabs((cva(1e-6, 0) - cva(-1e-6, 0)) / (2e-6 * m.scalars[x].S0) / h.dcva.scalar[x] - 1), std::fabs((cva(0, 1e-5) - cva(0, -1e-5)) / (2e-5 * m.scalars[x].vol) / h.vcva.scalar[x] - 1)});
        }
        const char* name[3] = {"sem CSA", "com CSA", "extinguisher com salto"};
        check(gap < 1e-9 && bump < 1e-4, std::string(name[kase]) + fmt(": delta e vega do hibrido = fita (%.0e) = motor refeito com o mercado mexido (%.0e)", gap, bump));
    }
    {  // o que os cenarios nao tem: a media dos cenarios no fim nao e o preco de hoje
        GenericConfig q = cfg;
        q.n_paths = 40000, q.pfe = false;
        std::printf("        call de dolar de 1 ano, R$ por 1 milhao de dolares:\n");
        for (double k : {0.9, 1.0, 1.15, 1.3}) {
            const auto t = option_on("t", "DI", FX, k * smile_forward(m, FX, 1.0), 1.0, 1e6, true);
            auto payoff = [&](const GenericMarket& g) { const auto r = GenericEngine(g, {one({t})}, {}, q).run(); return std::pair{r.cva, r.sets[0].epe[r.t.size() - 2]}; };
            const auto a = payoff(m), b = payoff(plain);
            std::printf("          strike/forward %.2f: hoje %8.0f (sem smile %8.0f); EPE no fim %8.0f; CVA %7.1f (sem %7.1f)\n", k, mtm(m, t), mtm(plain, t), a.second, a.first, b.first);
            if (k == 1.3) check(mtm(m, t) > 1.3 * mtm(plain, t) && a.first > 1.1 * b.first && a.first < b.first * mtm(m, t) / mtm(plain, t), "longe do dinheiro: preco e CVA sobem, e o CVA sobe menos (o fim dos cenarios nao conhece o smile)");
            if (k == 1.0) check(std::fabs(mtm(m, t) / mtm(plain, t) - 1) < 1e-12, "no dinheiro: nada muda");
        }
    }
    {  // rodada diaria e explain
        sample::DailyFiles files;
        files.commodities = data + "/commodities_ilustrativo.csv", files.fixings = data + "/fixings_ilustrativo.csv", files.smile = data + "/smile_ilustrativo.csv";
        sample::DailyBooks w({3, 2}, 7, files);
        const GenericConfig d = sample::daily_config(100);
        Snapshot a = w.now();
        double close = 0.0, other = 0.0, vols = 0.0;
        for (int k = 1; k <= 4; ++k) {
            const Snapshot b = w.next(false);
            const auto mv = market_moves(a, b);
            for (std::size_t i = 0; i < a.books.size(); ++i)
                for (std::size_t j = 0; j < a.books[i].sets.size(); ++j) {
                    const auto &p = a.books[i].sets[j], &c = b.books[i].sets[j];
                    const SetRun pr = official_run(a, p, d), cr = official_run(b, c, d);
                    const SetExplain x = explain_set(a, &p, &pr, b, &c, &cr, mv, d);
                    for (std::size_t q = 0; q < 4; ++q) {
                        double s = x.previous[q] - x.current[q];
                        for (const auto& r : x.rows) {
                            s += r.actual[q];
                            if (r.effect == Effect::Other) other = std::max(other, std::fabs(r.actual[q]));
                            if (r.effect == Effect::Vol) vols = std::max(vols, std::fabs(r.actual[q]));
                        }
                        close = std::max(close, std::fabs(s));
                    }
                }
            a = b;
        }
        check(close < 1e-6 && other < 1e-6 && vols > 0.0, fmt("explain com smile: D-1 + efeitos = D (%.0e) e nada sobra em 'other' (%.0e)", close, other));
        const GenericMarket pfe = simulation_market(a.market, *a.pfe);
        check(pfe.pricing && !pfe.pricing->smiles.empty() && a.market.smiles.count("COBRE") && a.market.smiles.at("COBRE").ratio(5000, 1) == 1.0 && a.market.smiles.at("COBREBRL").ratio(80e3, 1) > 1.0,
              "PFE apreca com o smile; commodity sem cotacao herda no composite o smile do dolar");
    }
    std::printf("\n%s\n", g_failures ? (std::to_string(g_failures) + " FALHA(S)").c_str() : "TUDO OK");
    return g_failures != 0;
} catch (const std::exception& e) {
    std::printf("[FALHOU] excecao: %s\n", e.what());
    return 1;
}
