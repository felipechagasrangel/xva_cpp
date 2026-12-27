// Commodities e fixings oficiais na rodada diária: sensibilidades em dólar, explain, fixing e estresse.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "qf/xasset/explain.hpp"
#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/views.hpp"

using namespace qf::xa::gmc;

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "[ OK  ]" : "[FALHOU]", what.c_str());
    if (!ok) ++g_failures;
}
static std::string fmt(const char* f, double a, double b = 0.0) {
    char s[256];
    std::snprintf(s, sizeof s, f, a, b);
    return s;
}
static double size(const Va4& a) {
    double d = 0.0;
    for (double x : a) d = std::max(d, std::fabs(x));
    return d;
}
template <class F>
static bool refuses(F&& f, const std::string& word) {
    try {
        f();
    } catch (const std::exception& e) {
        return std::string(e.what()).find(word) != std::string::npos;
    }
    return false;
}
static double sum(const std::vector<SensRow>& v, const std::string& kind, const std::string& factor, std::size_t m) {
    double s = 0.0;
    for (const auto& r : v)
        if (r.kind == kind && r.factor == factor) s += r.value[m];
    return s;
}
static SetExplain explain_one(const Snapshot& a, const Snapshot& b, const RatedSet& p, const RatedSet& c, const GenericConfig& cfg) {
    const SetRun pr = official_run(a, p, cfg), cr = official_run(b, c, cfg);
    return explain_set(a, &p, &pr, b, &c, &cr, market_moves(a, b), cfg);
}
// Só as linhas de curvas e ativos com efeito
static std::string factors(const SetExplain& x) {
    std::string s;
    for (const auto& r : x.rows)
        if (r.effect == Effect::Delta && size(r.actual) > 0.0) s += (s.empty() ? "" : ",") + r.factor;
    return s;
}
static const ExplainRow* row(const SetExplain& x, Effect e) {
    for (const auto& r : x.rows)
        if (r.effect == e) return &r;
    return nullptr;
}

static int run(const std::string& data, const std::string& tmp) {
    const sample::DailyFiles files{"", data + "/commodities_ilustrativo.csv", ""}, official{"", files.commodities, data + "/fixings_ilustrativo.csv"};
    const GenericConfig cfg = sample::daily_config(400);
    using W = sample::DailyBooks;

    {  // calendário do demo e leitura do arquivo
        bool inverse = true;
        for (int d = -30; d < 400; ++d) inverse &= W::day_of(W::date_of(d)) == d;
        check(inverse && W::date_of(0) == "2026-01-05" && W::date_of(5) == "2026-01-12" && W::date_of(-1) == "2026-01-02", "data <-> dia util, para a frente e para tras");
        check(refuses([] { W::day_of("2026-01-10"); }, "dia util") && refuses([] { W::day_of("2026-02-30"); }, "invalida") && refuses([] { W::day_of("26-1-5"); }, "invalida"), "fim de semana e data impossivel: recusa");
        auto bad = [&](const std::string& text, const std::string& word) {
            const std::string p = tmp + "/fix.csv";
            std::ofstream(p) << text;
            return refuses([&] { read_fixings(p, W::day_of); }, word);
        };
        const std::string h = "data,ativo,valor\n";
        check(bad("a,b,c\n2026-01-05,USDBRL,5\n", "cabecalho") && bad(h, "vazio") && bad(h + "2026-01-05,USDBRL,-5\n", "invalida") && bad(h + "2026-01-05,USDBRL,5x\n", "invalida") && bad(h + "2026-01-05,5\n", "invalida") &&
                  bad(h + "2026-01-05,USDBRL,5\n2026-01-05,USDBRL,6\n", "repetidos") && bad(h + "2026-01-10,USDBRL,5\n", "dia util"),
              "arquivo de fixings: cabecalho, vazio, valor, coluna, repetido e fim de semana recusados");
        const auto f = read_fixings(official.fixings, W::day_of);
        check(f.values.size() == 4 && f.find("USDBRL", 0) && !f.find("USDBRL", 500) && !f.need("EQ1", 0) && refuses([&] { f.need("USDBRL", 500); }, "falta USDBRL"), "ativo que o arquivo nao cita: spot. Citado com data faltando: erro");
    }
    W w({3, 2}, 7, files);
    const Snapshot d0 = w.now();
    {  // o resto da carteira não muda por haver commodities
        W a({3, 2}, 7), b({3, 2}, 7, official);
        double gap = 0.0;
        for (int d = 0; d < 4; ++d) {
            const Snapshot &x = d ? a.next() : a.now(), &y = d ? b.next() : b.now();
            for (std::size_t k = 0; k < x.market.scalars.size(); ++k) gap = std::max(gap, std::fabs(x.market.scalars[k].S0 - y.market.scalars[k].S0) + std::fabs(x.market.scalars[k].vol - y.market.scalars[k].vol));
            for (std::size_t c = 0; c < x.market.curves.size(); ++c)
                for (std::size_t j = 0; j < x.market.curves[c].f0.size(); ++j) gap = std::max(gap, std::fabs(x.market.curves[c].f0[j] - y.market.curves[c].f0[j]));
        }
        check(gap == 0.0 && d0.market.commodities.size() == 3, "ligar commodities nao muda o resto do mercado");
    }
    const auto cmd = dollar_commodities(d0.market);
    // o netting set sem CSA com mais trades de commodity
    std::vector<RatedSet> sets;
    for (const auto& b : d0.books)
        for (const auto& s : b.sets) {
            sets.push_back(s);
            sets.back().set.csa.reset();
        }
    RatedSet all = sets[0];  // todas as commodities num netting set só, sem mais nada
    all.set.id = "TODAS", all.set.trades.clear();
    for (const auto& s : sets)
        for (const auto& t : s.set.trades)
            if (t.id[0] == 'K') all.set.trades.push_back(t);
    check(all.set.trades.size() == 12, "quatro trades de cada commodity: termo, media com a PTAX do dia, media com a final e quanto");

    {  // sensibilidade em cada coordenada = diferença central, com o resto parado
        const SetRun base = official_run(d0, all, cfg);
        const auto rows = sensitivity_rows(base.engine, base.r);
        auto bump = [&](auto&& change, double unit = 1.0) {
            Va4 v[2];
            for (int k = 0; k < 2; ++k) {
                Snapshot s = d0;
                change(s.market, k ? -1.0 : 1.0);
                v[k] = va4(set_engine(s, s.market, all.rating, all.set, [&] { GenericConfig c = cfg; c.pfe = false; return c; }()).run());
            }
            Va4 d = v[0] - v[1];
            for (double& x : d) x *= 0.5 * unit;
            return d;
        };
        double worst = 0.0;
        std::string at;
        auto compare = [&](const std::string& kind, const std::string& f, const Va4& d) {
            for (const std::size_t m : {0, 1, 2}) {
                const double e = std::fabs(sum(rows, kind, f, m) / d[m] - 1.0);
                if (e > worst) worst = e, at = kind + " " + f + " " + kVaNames[m];
            }
        };
        // câmbio e preço: choque de 0,1%, e a linha é por 1%
        compare("spot", "USDBRL", bump([&](GenericMarket& m, double s) {
            m.scalars[m.scalar("USDBRL")].S0 *= 1.0 + 0.001 * s;
            for (const auto& d : cmd) m.scalars[d.C].S0 *= 1.0 + 0.001 * s;
        }, 10.0));
        for (const auto& d : cmd) {
            compare("spot", d.code, bump([&](GenericMarket& m, double s) { m.scalars[d.C].S0 *= 1.0 + 0.001 * s; }, 10.0));
            compare("future", d.curve_name(), bump([&](GenericMarket& m, double s) {
                for (double& y : m.curves[d.y].f0) y -= 1e-4 * s;
            }));
        }
        compare("curve", "USD", bump([&](GenericMarket& m, double s) {
            for (double& y : m.curves[m.curve("USD")].f0) y += 1e-4 * s;
            for (const auto& d : cmd)
                for (double& y : m.curves[d.y].f0) y += 1e-4 * s;
        }));
        check(worst < 0.02, fmt("dolar, preco em US$, curva futura e juro em dolar, cada um com os outros parados = diferenca central (pior %.2f%%, ", 100 * worst) + at + ")");
    }

    // um fator de cada vez: o efeito aparece no nome certo, e em nenhum outro
    auto one = [&](auto&& change) {
        Snapshot z = d0;
        change(z.market);
        return explain_one(d0, z, all, all, cfg);
    };
    {
        const auto x = one([&](GenericMarket& m) {
            m.scalars[m.scalar("USDBRL")].S0 *= 1.01;
            for (const auto& d : cmd) m.scalars[d.C].S0 *= 1.01;
        });
        const auto y = one([&](GenericMarket& m) { m.scalars[cmd[0].C].S0 *= 1.01; });
        const auto z = one([&](GenericMarket& m) {
            for (double& v : m.curves[cmd[0].y].f0) v -= 20e-4;
        });
        const auto u = one([&](GenericMarket& m) {
            for (double& v : m.curves[m.curve("USD")].f0) v += 10e-4;
            for (const auto& d : cmd)
                for (double& v : m.curves[d.y].f0) v += 10e-4;
        });
        check(factors(x) == "USDBRL" && factors(y) == cmd[0].code && factors(z) == cmd[0].curve_name() && factors(u) == "USD", "so o dolar, so o preco, so a curva futura, so o juro em dolar: cada um na sua linha (" + factors(x) + " | " + factors(y) + " | " + factors(z) + " | " + factors(u) + ")");
        double slip = 0.0;
        bool hedge = true;
        for (const SetExplain* e : {&x, &y, &z, &u}) {
            const DayFiles& f = e->files;
            slip = std::max(slip, std::fabs(total(f.slippage()) / total(f.explain_market())));
            hedge &= size(e == &u ? f.hedge_spot : f.hedge_dv01) == 0.0 && size(e == &u ? f.hedge_dv01 : f.hedge_spot) > 0.0;
        }
        check(slip < 0.05 && hedge, fmt("o hedge tira o efeito (sobra no maximo %.1f%%); curva futura fica com os ativos, e nao no DV01", 100 * slip));
    }

    {  // fixing: conta à mão, com mais de um dia de uma vez
        OfficialFixings f;
        for (int d = 1; d <= 3; ++d) f.values["USDBRL"][d] = 5.0 + 0.1 * d, f.values["BRENT"][d] = 80.0 + d;
        auto years = [](int n) { return n / double(kDaysPerYear); };
        CommodityDeal c{"BRENTBRL"};
        c.K = 80, c.T_pay = years(10), c.quantity = 1.0;
        for (int d = 1; d <= 3; ++d) c.average.push_back({years(d), 1.0 / 3, {}});
        CommodityDeal u = c;
        u.fx = CommodityFx::Dollar, u.pay = CommodityPay::Call, u.final_ptax = true;
        const auto a = *age(commodity_trade("A", c), 3, d0.market, d0.market, &f, 3), b = *age(commodity_trade("B", u), 3, d0.market, d0.market, &f, 3);
        double gap = 0.0;
        for (int d = 1; d <= 3; ++d) {
            const std::size_t i = static_cast<std::size_t>(d - 1);
            gap = std::max({gap, std::fabs(*a.flows[0].average[i].value - (80.0 + d) * (5.0 + 0.1 * d)), std::fabs(*b.flows[0].average[i].value - (80.0 + d))});
        }
        check(gap < 1e-12 && std::fabs(*b.flows[0].per_fixing - 5.3) < 1e-12, "tres dias de uma vez: cada data com o seu preco e a sua PTAX; PTAX final = a do ultimo dia");
        u.final_ptax = false;
        const auto e = *age(commodity_trade("E", u), 3, d0.market, d0.market, &f, 3);
        double both = 0.0;
        for (int d = 1; d <= 3; ++d) both = std::max({both, std::fabs(*e.flows[0].average[d - 1].value - (80.0 + d)), std::fabs(*e.flows[0].average[d - 1].per_value - (5.0 + 0.1 * d))});
        check(both < 1e-12 && !e.flows[0].per_fixing, "opcao com a PTAX de cada dia: guarda preco e PTAX de cada data");
        f.values["USDBRL"].erase(2);
        check(refuses([&] { age(commodity_trade("A", c), 3, d0.market, d0.market, &f, 3); }, "falta USDBRL"), "PTAX de um dia faltando: para com erro");
        f.values.erase("USDBRL");
        const auto s = *age(commodity_trade("A", c), 3, d0.market, d0.market, &f, 3);
        check(std::fabs(*s.flows[0].average[1].value - 82.0 * d0.market.scalars[d0.market.scalar("USDBRL")].S0) < 1e-10, "arquivo so com a commodity: preco oficial x dolar do fechamento");
        const auto n = *age(forward_on("N", "DI", "USDBRL", 5.4, years(1), years(3), 1.0), 1, d0.market, d0.market, &(f.values["USDBRL"][1] = 5.55, f), 1);
        check(*n.flows[0].fixing == 5.55, "NDF de dolar ja existente tambem fixa na PTAX");
    }
    {  // rodada: explain com fixings todo dia
        W a({3, 2}, 7, files), b({3, 2}, 7, official);
        Snapshot p = a.now(), q = b.now();
        double close = 0.0, other = 0.0, fix = 0.0, di_gap = 0.0, moved = 0.0, slip = 0.0;
        int with = 0, without = 0, days = 0;
        for (int d = 1; d <= 6; ++d) {
            const Snapshot x = a.next(false), y = b.next(false);
            if (d >= 5) {  // aqui as duas médias já estão correndo
                ++days;
                for (std::size_t k = 0; k < x.books.size(); ++k)
                    for (std::size_t n = 0; n < x.books[k].sets.size(); ++n) {
                        const auto spot = explain_one(p, x, p.books[k].sets[n], x.books[k].sets[n], cfg), off = explain_one(q, y, q.books[k].sets[n], y.books[k].sets[n], cfg);
                        for (const auto* e : {&spot, &off}) {
                            Va4 s = e->previous;
                            for (const auto& r : e->rows) add(s, r.actual);
                            close = std::max(close, size(s - e->current)), other = std::max(other, size(row(*e, Effect::Other)->actual) / size(e->current));
                            if (e == &spot || y.books[k].sets[n].set.csa) continue;
                            for (const auto& r : e->rows)
                                if (r.effect == Effect::Delta) {
                                    moved += std::fabs(total(r.actual)), slip += std::fabs(total(r.actual) - total(r.predicted));
                                    if (r.factor == "DI") di_gap = std::max(di_gap, std::fabs(total(r.actual) - total(r.predicted)) / std::fabs(total(r.actual)));
                                }
                        }
                        without += row(spot, Effect::Fixing) != nullptr;
                        if (const auto* r = row(off, Effect::Fixing)) ++with, fix = std::max(fix, size(r->actual));
                    }
            }
            p = x, q = y;
        }
        check(close < 1e-6 && other < 1e-9, fmt("com fixing todo dia: D-1 + efeitos = D (%.0e), e nada sobra em 'other' (%.0e)", close, other));
        check(without == 0 && with >= days && fix > 0.0, fmt("PTAX diferente do spot: linha propria no explain (%.0f netting sets, ate R$ %.2f). Sem o arquivo, a linha nao existe", with, fix));
        check(di_gap < 0.05 && slip < 0.05 * moved, fmt("o fixing do dolar nao cai na linha do DI (%.1f%%); slippage de curvas e ativos %.1f%% do efeito", 100 * di_gap, 100 * slip / moved));
    }
    {  // estresse: cada cenário contra a rodada inteira
        const SetRun base = official_run(d0, all, cfg);
        const auto rows = stress_set(d0, all, base, cfg);
        const auto shocks = book_shocks(true);
        double gap = 0.0, jump = 0.0, mtm = 0.0;
        for (std::size_t k = 0; k < shocks.size(); ++k) {
            RatedSet q = all;
            const auto scale = rating_scale(d0);
            const std::size_t at = static_cast<std::size_t>(std::find(scale.begin(), scale.end(), q.rating) - scale.begin());
            if (shocks[k].rating_down) q.rating = scale[std::min(at + 1, scale.size() - 1)];
            q.set = with_default_jump(q.set, shocks[k].shock);
            const SetRun full = official_run(shocked(d0, shocks[k].shock), q, cfg);
            gap = std::max(gap, size(full.v - rows[k].v) / (1.0 + size(full.v)));
            if (shocks[k].shock.default_fx_pct != 0.0) jump = std::fabs(rows[k].v[0] / base.v[0] - 1.0);
            if (shocks[k].shock.commodity_pct != 0.0) mtm = std::max(mtm, std::fabs(rows[k].mtm - base.engine.dump_path(0).mtm[0]));
        }
        check(rows.size() == 11 && book_shocks().size() == 9 && gap < 1e-9 && mtm > 0.0, fmt("onze cenarios de estresse, dois de commodity = rodada completa (%.0e)", gap));
        RatedSet only = all;  // só o termo em reais: não há USDBRL em nenhum fluxo
        std::erase_if(only.set.trades, [](const GenericTrade& t) { return t.id != "K100A"; });
        check(jump > 0.0 && !in_dollar(only.set) && in_dollar(only.set, d0.market.commodities), "termo de commodity em reais tambem depende do salto do dolar no default");
        double pv = 0.0;
        for (const auto& f : cash_flows(d0.market, all.set.trades)) pv += f.pv;
        check(std::fabs(pv - base.engine.dump_path(0).mtm[0]) < 1e-6 * std::fabs(pv) + 1e-3, "fluxos das commodities somam o MtM");
    }
    std::printf(g_failures ? "\n%d FALHA(S)\n" : "\nTUDO OK (%d falhas)\n", g_failures);
    return g_failures != 0;
}

int main(int argc, char** argv) {
    try {
        const std::string tmp = argc > 2 ? argv[2] : ".";
        std::filesystem::create_directories(tmp);
        return run(argc > 1 ? argv[1] : "data", tmp);
    } catch (const std::exception& e) {
        std::printf("erro: %s\n", e.what());
        return 1;
    }
}
