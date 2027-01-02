#pragma once
// MERCADO DA PASTA: rodada, feriados, curvas, ativos, vols, correlações, crédito e funding.

#include <filesystem>
#include <set>

#include "qf/xasset/book_io/case.hpp"
#include "qf/xasset/cds.hpp"
#include "qf/xasset/commodity.hpp"
#include "qf/xasset/currency.hpp"
#include "qf/xasset/smile.hpp"

namespace qf::xa::book_io {

namespace detail {
using namespace qf::xa::gmc;

// rodada.csv: item,valor
inline void read_round(Case& c) {
    Table t;
    read_table(t, c.folder, "rodada.csv", {"item", "valor"}, {}, true, c.issues);
    auto& g = c.config;
    g.n_paths = 5000, g.grid = GridKind::FromCsa, g.event_nodes = g.stable_draws = true;
    g.funding_collateral = FundingCollateral::FromCsa;
    std::set<std::string> seen;
    for (const Row& r : t.rows)
        c.issues.guard(t.file, r.line, [&] {
            const std::string& k = r.need("item");
            if (!seen.insert(k).second) throw std::invalid_argument("item repetido '" + k + "'");
            if (k == "data") c.today = r.day("valor"), c.data.date = r.text("valor");
            else if (k == "caminhos") {
                const double n = r.positive("valor");
                if (n != std::floor(n) || n > 1e7 || static_cast<long>(n) % 2) throw std::invalid_argument("caminhos: numero par, ate 10 milhoes");
                g.n_paths = static_cast<std::size_t>(n);
            } else if (k == "semente") g.seed = static_cast<std::uint64_t>(r.positive("valor"));
            else if (k == "quantil_pfe") {
                g.pfe_quantile = r.number("valor");
                if (!(g.pfe_quantile > 0.5 && g.pfe_quantile < 1.0)) throw std::invalid_argument("quantil_pfe entre 0.5 e 1 (95% se escreve 0.95)");
            } else if (k == "lgd_propria") {
                c.data.own.lgd = r.number("valor");
                if (!(c.data.own.lgd > 0.0 && c.data.own.lgd <= 1.0)) throw std::invalid_argument("lgd_propria entre 0 e 1 (60% se escreve 0.6)");
            } else if (k == "fva_abate_colateral") g.funding_collateral = r.flag("valor", true) ? FundingCollateral::FromCsa : FundingCollateral::None;
            else if (k == "ponderar_sobrevivencia") g.survival_weighting = r.flag("valor", true);
            else throw std::invalid_argument("item desconhecido '" + k + "'. Use data, caminhos, semente, quantil_pfe, lgd_propria, fva_abate_colateral ou ponderar_sobrevivencia");
        });
    if (t.present && !seen.count("data")) c.issues.error(t.file, 0, "falta o item 'data', a data da carteira");
}

inline void read_holidays(Case& c) {
    Table t;
    read_table(t, c.folder, "feriados.csv", {"data"}, {"nome"}, false, c.issues);
    if (!t.present) return;
    std::set<long> h;
    for (const Row& r : t.rows) c.issues.guard(t.file, r.line, [&] { h.insert(r.day("data")); });
    c.calendar = BusinessCalendar(h);
}

// curvas.csv: curva,data,desconto. Entre duas datas, a taxa a termo é constante; depois da última, igual à do último trecho
inline std::map<std::string, std::vector<double>> read_curves(Case& c) {
    Table t;
    read_table(t, c.folder, "curvas.csv", {"curva", "data", "desconto"}, {}, true, c.issues);
    std::map<std::string, std::map<int, std::pair<double, int>>> points;  // curva -> dia útil -> (desconto, linha)
    for (const Row& r : t.rows)
        c.issues.guard(t.file, r.line, [&] {
            const long day = r.day("data");
            const double P = r.positive("desconto");
            const int n = c.calendar.between(c.today, day);
            if (n < 0) throw std::invalid_argument("data antes da data da carteira");
            if (n == 0) {
                if (std::fabs(P - 1.0) > 1e-9) throw std::invalid_argument("o desconto de hoje e 1");
                return;
            }
            const double rate = -std::log(P) * kDaysPerYear / n;
            if (std::fabs(rate) > 0.60) throw std::invalid_argument("desconto " + r.text("desconto") + " da uma taxa de " + num(100.0 * rate) + "% ao ano. A coluna pede o fator de desconto (0.88), e nao a taxa");
            const auto [at, fresh] = points[r.need("curva")].try_emplace(n, P, r.line);
            if (!fresh && std::fabs(at->second.first / P - 1.0) > 1e-9) throw std::invalid_argument("outra linha (" + std::to_string(at->second.second) + ") da outro desconto para o mesmo dia util");
        });
    std::map<std::string, std::vector<double>> out;
    int longest = 0;
    for (const auto& [name, p] : points) longest = std::max(longest, p.rbegin()->first);
    const int months = longest / kDaysPerBucket + 2;
    for (const auto& [name, p] : points) {
        std::vector<std::pair<int, double>> y{{0, 0.0}};  // (dia, -ln P)
        for (const auto& [n, v] : p) y.push_back({n, -std::log(v.first)});
        auto at = [&](int n) {
            std::size_t k = 1;
            while (k + 1 < y.size() && n > y[k].first) ++k;
            const auto &a = y[k - 1], &b = y[k];
            return a.second + (b.second - a.second) * (n - a.first) / (b.first - a.first);
        };
        auto& f = out[name];
        for (int j = 0; j < months; ++j) f.push_back(12.0 * (at((j + 1) * kDaysPerBucket) - at(j * kDaysPerBucket)));
        c.curve_days[name] = p.rbegin()->first;
        // o motor guarda uma taxa por mês: quanto isso muda os descontos informados?
        double worst = 0.0, I = 0.0;
        int where = 0, day = 0;
        for (const auto& [n, v] : p) {
            for (; day < n; ++day) I += f[static_cast<std::size_t>(day / kDaysPerBucket)] / kDaysPerYear;
            const double gap = 1e4 * std::fabs(std::exp(-I) / v.first - 1.0);
            if (gap > worst) worst = gap, where = n;
        }
        if (worst > 1.0) c.issues.warn(t.file, p.at(where).second, "curva " + name + ": uma taxa por mes muda este desconto em " + num(std::round(10.0 * worst) / 10.0) + " bp. E a precisao da grade, nao um erro no arquivo");
        for (std::size_t j = 0; j < f.size(); ++j)
            if (std::fabs(f[j]) > 0.60) {
                c.issues.error(t.file, 0, "curva " + name + ": taxa a termo de " + num(100.0 * f[j]) + "% ao ano no mes " + std::to_string(j) + ". Confira os descontos vizinhos");
                break;
            }
    }
    return out;
}

struct Vols {
    std::map<std::string, std::vector<std::vector<double>>> curve;           // por curva: [fator][mês]
    std::map<std::string, std::pair<std::vector<double>, std::vector<double>>> asset;  // mudanças de faixa e vol de cada faixa
    CorrelationData corr;
    bool ok = false;
};

// Vols e correlações. `tag` = "" para os preços e "_pfe" para as históricas. `base`: o que vale quando o arquivo _pfe não existe
inline Vols read_vols(Case& c, const std::string& tag, std::size_t months, const std::vector<std::string>& assets, const std::set<std::string>& curves, const Vols* base) {
    Vols v;
    const std::size_t before = c.issues.errors();
    Table t, a, r3;
    read_table(t, c.folder, "vols_curvas" + tag + ".csv", {"curva", "fator", "mes", "vol"}, {}, !base, c.issues);
    std::map<std::string, std::map<int, std::map<int, double>>> q;
    for (const Row& r : t.rows)
        c.issues.guard(t.file, r.line, [&] {
            const std::string& n = r.need("curva");
            if (!curves.count(n)) throw std::invalid_argument("a curva " + n + " nao esta em curvas.csv");
            const double k = r.number("fator"), m = r.number("mes"), x = r.number("vol");
            if (k != std::floor(k) || k < 0.0 || k > 9.0) throw std::invalid_argument("fator: 0, 1, 2...");
            if (m != std::floor(m) || m < 0.0) throw std::invalid_argument("mes: inteiro, 0, 1, 2...");
            if (std::fabs(x) > 0.20) throw std::invalid_argument("vol " + r.text("vol") + " alta demais: e a vol normal ao ano, em fracao (100 bp se escreve 0.01)");
            if (!q[n][static_cast<int>(k)].emplace(static_cast<int>(m), x).second) throw std::invalid_argument("curva, fator e mes repetidos");
        });
    for (const auto& [n, factors] : q) {
        int want = 0;
        for (const auto& [k, points] : factors) {
            if (k != want++) c.issues.error(t.file, 0, "curva " + n + ": os fatores sao numerados 0, 1, 2..., sem pular");
            std::vector<double> row;
            for (std::size_t j = 0; j < months; ++j) {  // reta entre os meses informados, constante fora
                const auto hi = points.lower_bound(static_cast<int>(j));
                if (hi == points.end()) row.push_back(points.rbegin()->second);
                else if (hi == points.begin() || hi->first == static_cast<int>(j)) row.push_back(hi->second);
                else {
                    const auto lo = std::prev(hi);
                    row.push_back(lo->second + (hi->second - lo->second) * (static_cast<double>(j) - lo->first) / (hi->first - lo->first));
                }
            }
            v.curve[n].push_back(std::move(row));
        }
    }
    if (!t.present && base) v.curve = base->curve;
    else if (base)
        for (const auto& [n, rows] : base->curve)
            if (!v.curve.count(n)) c.issues.error(t.file, 0, "falta a curva " + n + ", que tem vol em vols_curvas.csv");
    if (t.present && base && v.curve.count("SOFR") && !base->curve.count("SOFR")) c.issues.error(t.file, 0, "a SOFR tem vol aqui e nao em vols_curvas.csv");

    read_table(a, c.folder, "vols_ativos" + tag + ".csv", {"ativo", "meses", "vol"}, {}, !base, c.issues);
    std::map<std::string, std::map<int, double>> s;
    for (const Row& r : a.rows)
        c.issues.guard(a.file, r.line, [&] {
            const std::string& n = r.need("ativo");
            if (std::find(assets.begin(), assets.end(), n) == assets.end()) throw std::invalid_argument("o ativo " + n + " nao esta em ativos.csv");
            const double m = r.number("meses", 0.0), x = r.positive("vol");
            if (m != std::floor(m) || m < 0.0) throw std::invalid_argument("meses: inteiro, ou vazio para uma vol so");
            if (x > 2.0) throw std::invalid_argument("vol " + r.text("vol") + " alta demais: 15% se escreve 0.15");
            if (!s[n].emplace(static_cast<int>(m), x).second) throw std::invalid_argument("ativo e meses repetidos");
        });
    for (const auto& [n, points] : s) {  // da vol até cada prazo para a vol de cada trecho
        auto& [edges, sigma] = v.asset[n];
        if (points.count(0) && points.size() > 1) c.issues.error(a.file, 0, "ativo " + n + ": ou uma linha sem meses, ou uma por prazo");
        double T0 = 0.0, w0 = 0.0;
        for (const auto& [m, x] : points) {
            const double T = m ? m / 12.0 : 1.0, w = x * x * T;
            if (w < w0) {
                c.issues.error(a.file, 0, "ativo " + n + ": a variancia ate " + std::to_string(m) + " meses e menor que a do prazo anterior. A vol pedida e a media ate o prazo, e nao a do trecho");
                break;
            }
            sigma.push_back(std::sqrt((w - w0) / (T - T0))), edges.push_back(T), T0 = T, w0 = w;
        }
        edges.pop_back();
    }
    if (!a.present && base) v.asset = base->asset;
    else
        for (const auto& n : assets)
            if (!v.asset.count(n)) c.issues.error(a.file, 0, "falta a vol do ativo " + n);

    read_table(r3, c.folder, "correlacoes" + tag + ".csv", {"a", "b", "correlacao"}, {}, !base, c.issues);
    if (!r3.present) {
        if (base) v.corr = base->corr;
        v.ok = c.issues.errors() == before;
        return v;
    }
    std::vector<std::string> names;
    std::map<std::string, std::string> curve_of;
    std::set<std::string> still;  // fator com vol zero: a correlação não importa
    for (const auto& [n, rows] : v.curve)
        for (std::size_t k = 0; k < rows.size(); ++k) {
            names.push_back(n + "#" + std::to_string(k)), curve_of[names.back()] = n;
            if (std::all_of(rows[k].begin(), rows[k].end(), [](double x) { return x == 0.0; })) still.insert(names.back());
        }
    names.insert(names.end(), assets.begin(), assets.end());
    std::map<std::pair<std::string, std::string>, double> given;
    for (const Row& r : r3.rows)
        c.issues.guard(r3.file, r.line, [&] {
            const std::string &x = r.need("a"), &y = r.need("b");
            for (const auto& n : {x, y})
                if (std::find(names.begin(), names.end(), n) == names.end()) throw std::invalid_argument("fator desconhecido '" + n + "'. Curva: nome#fator, como DI#0; ativo: o nome dele");
            const double p = r.number("correlacao");
            if (std::fabs(p) > 1.0) throw std::invalid_argument("correlacao fora de -1 a 1 (30% se escreve 0.3)");
            if (x == y) {
                if (p != 1.0) throw std::invalid_argument("a correlacao de um fator com ele mesmo e 1");
                return;
            }
            const auto [at, fresh] = given.emplace(std::minmax(x, y), p);
            if (!fresh && std::fabs(at->second - p) > 1e-9) throw std::invalid_argument("este par aparece duas vezes, com valores diferentes");
        });
    const std::size_t n = names.size();
    std::vector<double> R(n * n, 0.0);
    std::size_t missing = 0;
    std::string first;
    for (std::size_t i = 0; i < n; ++i) {
        R[i * n + i] = 1.0;
        for (std::size_t j = 0; j < i; ++j) {
            const auto it = given.find(std::minmax(names[i], names[j]));
            const auto ci = curve_of.find(names[i]), cj = curve_of.find(names[j]);
            if (it != given.end()) R[i * n + j] = R[j * n + i] = it->second;
            else if (!(ci != curve_of.end() && cj != curve_of.end() && ci->second == cj->second) && !still.count(names[i]) && !still.count(names[j]))
                if (!missing++) first = names[j] + " com " + names[i];
        }
    }
    if (missing) c.issues.error(r3.file, 0, "faltam " + std::to_string(missing) + " pares, a comecar por " + first + ". Escreva 0 se a correlacao for mesmo zero");
    c.issues.guard(r3.file, 0, [&] {
        v.corr = CorrelationData(names, R);
        try {
            (void)v.corr.cholesky(names);
        } catch (const std::domain_error&) {
            throw std::invalid_argument("as correlacoes se contradizem (a matriz nao e positiva definida). Em geral e um par com o sinal trocado, ou correlacoes tiradas de periodos diferentes");
        }
    });
    v.ok = c.issues.errors() == before;
    return v;
}

inline GenericMarket build_market(const std::map<std::string, std::vector<double>>& f, const std::vector<ScalarRiskFactors>& assets, const Vols& v) {
    GenericMarket m;
    m.numeraire = "DI", m.corr = v.corr;
    auto minus = [](std::vector<double> a, const std::vector<double>& b) {
        for (std::size_t j = 0; j < a.size(); ++j) a[j] -= b[j];
        return a;
    };
    for (const auto& [name, rows] : v.curve) {
        CurveRiskFactors c;
        c.name = name, c.f0 = f.at(name), c.vol = rows;
        if (name == "SOFR") c.discounted_by = "USD";
        m.curves.push_back(std::move(c));
    }
    if (f.count("SOFR") && !v.curve.count("SOFR")) m.curves.push_back(derived_curve("SOFR", "USD", minus(f.at("SOFR"), f.at("USD"))));
    if (f.count("DAP") && !v.curve.count("DAP")) m.curves.push_back(derived_curve("DAP", "DI", minus(f.at("DAP"), f.at("DI"))));
    for (ScalarRiskFactors x : assets) {
        const auto& [edges, sigma] = v.asset.at(x.name);
        set_vol_term(x, edges, sigma);
        m.scalars.push_back(std::move(x));
    }
    return m;
}

inline void read_market_files(Case& c) {
    const auto f = read_curves(c);
    Table t;
    read_table(t, c.folder, "ativos.csv", {"ativo", "spot", "curva"}, {}, true, c.issues);
    std::vector<ScalarRiskFactors> assets;
    std::vector<std::string> names;
    std::map<std::string, std::string> user;  // curva -> ativo
    for (const Row& r : t.rows)
        c.issues.guard(t.file, r.line, [&] {
            ScalarRiskFactors x;
            x.name = r.need("ativo"), x.S0 = r.positive("spot");
            const std::string& curve = r.need("curva");
            if (std::find(names.begin(), names.end(), x.name) != names.end()) throw std::invalid_argument("ativo repetido " + x.name);
            if (!f.count(curve)) throw std::invalid_argument("a curva " + curve + " nao esta em curvas.csv");
            if (curve == "DI") throw std::invalid_argument("a curva do ativo e a do outro lado do cambio (USD para USDBRL, DAP para o IPCA), e nao a DI");
            if (const auto [at, fresh] = user.emplace(curve, x.name); !fresh) throw std::invalid_argument("a curva " + curve + " ja e a de " + at->second + ". Cada ativo tem a sua");
            if (x.name == "IPCA" && x.S0 != 1.0) throw std::invalid_argument("o IPCA de hoje e 1: a inflacao passada entra no acumulado de cada perna");
            x.drift = RateDifferential("DI", curve);
            names.push_back(x.name), assets.push_back(std::move(x));
        });
    std::set<std::string> curves;
    for (const auto& [n, v] : f) curves.insert(n);
    if (!curves.count("DI")) c.issues.error("curvas.csv", 0, "falta a curva DI, a do desconto em reais");
    if (curves.count("SOFR") && !curves.count("USD")) c.issues.error("curvas.csv", 0, "a SOFR pede tambem a curva USD (o cupom cambial, que desconta os fluxos em dolar)");
    if (c.issues.errors()) return;
    const Vols va = read_vols(c, "", f.at("DI").size(), names, curves, nullptr);
    for (const auto& n : curves) {
        if (va.curve.count(n)) continue;
        if (n == "SOFR") c.issues.warn("vols_curvas.csv", 0, "sem vol para a SOFR: a diferenca para o cupom cambial fica parada, e a SOFR anda junto com a USD");
        else if (n == "DAP") c.issues.warn("vols_curvas.csv", 0, "sem vol para a DAP: a inflacao esperada fica parada, e a DAP anda junto com a DI");
        else c.issues.error("vols_curvas.csv", 0, "falta a vol da curva " + n + ". Se ela nao se mexe, escreva uma linha com vol 0");
    }
    if (c.issues.errors()) return;
    auto exists = [&](const std::string& n) { return std::filesystem::exists(c.folder + "/" + n); };
    const bool own_pfe = exists("vols_curvas_pfe.csv") || exists("vols_ativos_pfe.csv") || exists("correlacoes_pfe.csv");
    GenericMarket m, h;
    if (!c.issues.guard("curvas.csv", 0, [&] { m = build_market(f, assets, va); })) return;
    h = m;
    if (own_pfe) {
        for (const char* n : {"vols_curvas", "vols_ativos", "correlacoes"})
            if (!exists(std::string(n) + "_pfe.csv")) c.issues.warn(std::string(n) + "_pfe.csv", 0, "nao existe: o PFE usa " + std::string(n) + ".csv, junto com os outros arquivos _pfe");
        const Vols hist = read_vols(c, "_pfe", f.at("DI").size(), names, curves, &va);
        if (!hist.ok || !c.issues.guard("vols_curvas_pfe.csv", 0, [&] { h = build_market(f, assets, hist); })) return;
        h.vol_source = "historica";
    }
    bool more = false;
    auto extend = [&](const char* file, auto&& add) {
        if (exists(file)) more = true, c.issues.guard(file, 0, [&] { m = add(std::move(m), false), h = add(std::move(h), true); });
    };
    extend("moedas.csv", [&](GenericMarket x, bool hist) { return add_currencies(std::move(x), c.folder + "/moedas.csv", nullptr, hist); });
    extend("commodities.csv", [&](GenericMarket x, bool hist) { return add_commodities(std::move(x), c.folder + "/commodities.csv", hist); });
    extend("cds.csv", [&](GenericMarket x, bool hist) { return add_references(std::move(x), c.folder + "/cds.csv", hist); });
    if (c.issues.errors()) return;
    if (own_pfe || more) c.data.pfe = real_world(m, h);
    if (exists("smile.csv")) c.issues.guard("smile.csv", 0, [&] { m = add_smiles(std::move(m), read_smiles(c.folder + "/smile.csv")); });
    if (exists("fixings.csv"))
        c.issues.guard("fixings.csv", 0, [&] {
            c.data.fixings = read_fixings(c.folder + "/fixings.csv", [&](const std::string& s) {
                const long d = parse_day(s);
                if (!c.calendar.is_business(d)) throw std::invalid_argument("fixing em " + s + ", que nao e dia util");
                return c.calendar.between(c.today, d);
            });
        });
    c.data.market = std::move(m);
}

// credito.csv: rating,anos,pd (acumulada). PROPRIO é o nosso
inline void read_credit(Case& c) {
    Table t;
    read_table(t, c.folder, "credito.csv", {"rating", "anos", "pd"}, {}, true, c.issues);
    std::map<std::string, std::map<double, double>> q;
    for (const Row& r : t.rows)
        c.issues.guard(t.file, r.line, [&] {
            const double T = r.positive("anos"), p = r.number("pd");
            if (!(p >= 0.0 && p < 1.0)) throw std::invalid_argument("pd acumulada entre 0 e 1 (2% se escreve 0.02)");
            if (!q[r.need("rating")].emplace(T, p).second) throw std::invalid_argument("rating e prazo repetidos");
        });
    for (const auto& [name, points] : q) {
        StepCurve h{{}, {}};
        double T0 = 0.0, H0 = 0.0;
        for (const auto& [T, p] : points) {
            const double H = -std::log(1.0 - p);
            if (H < H0) {
                c.issues.error(t.file, 0, "rating " + name + ": a pd de " + num(T) + " anos e menor que a do prazo anterior. A coluna pede a pd acumulada desde hoje, e nao a de cada ano");
                break;
            }
            h.values.push_back((H - H0) / (T - T0)), h.edges.push_back(T), T0 = T, H0 = H;
        }
        h.edges.pop_back();
        if (h.values.size() != h.edges.size() + 1) continue;
        if (name == "PROPRIO") c.data.own.hazard = h;
        else c.data.hazard[name] = h;
    }
    if (t.present && !q.count("PROPRIO")) c.issues.warn(t.file, 0, "sem o rating PROPRIO: o DVA sai zero, e o CVA e unilateral");
}

// funding.csv: curva,ate_anos,spread_bp. O spread de cada trecho sobre o CDI; o último trecho não tem ate_anos
inline void read_funding(Case& c) {
    Table t;
    read_table(t, c.folder, "funding.csv", {"curva", "ate_anos", "spread_bp"}, {}, true, c.issues);
    std::map<std::string, StepCurve*> to{{"captacao", &c.data.fund.borrow}, {"aplicacao", &c.data.fund.lend}, {"colateral_recebido", &c.data.col_rec}, {"colateral_entregue", &c.data.col_post}};
    std::map<std::string, std::map<double, double>> q;
    for (const Row& r : t.rows)
        c.issues.guard(t.file, r.line, [&] {
            const std::string& k = r.one_of("curva", {"captacao", "aplicacao", "colateral_recebido", "colateral_entregue"});
            const double T = r.has("ate_anos") ? r.positive("ate_anos") : 1e9, x = r.number("spread_bp");
            if (std::fabs(x) > 3000.0) throw std::invalid_argument("spread de " + r.text("spread_bp") + " bp: alto demais");
            if (x != 0.0 && std::fabs(x) < 0.2) c.issues.warn(t.file, r.line, "spread de " + r.text("spread_bp") + " bp: a coluna e em bp (0,80% se escreve 80)");
            if (!q[k].emplace(T, x).second) throw std::invalid_argument("curva e prazo repetidos");
        });
    for (auto& [name, curve] : to) {
        const auto it = q.find(name);
        if (it == q.end()) {
            *curve = flat_curve(0.0);
            if (t.present && name[0] != 'c') c.issues.warn(t.file, 0, "sem a curva " + name + ": spread zero");
            if (t.present && name == "captacao") c.issues.warn(t.file, 0, "sem a curva captacao: spread zero, e o FVA de captacao sai zero");
            continue;
        }
        *curve = StepCurve{{}, {}};
        for (const auto& [T, x] : it->second) curve->edges.push_back(T), curve->values.push_back(1e-4 * x);
        curve->edges.pop_back();
    }
}
}  // namespace detail

// Tudo o que não depende dos trades. Com erro na data ou no mercado, o resto não é lido
inline bool read_market_side(Case& c) {
    detail::read_round(c);
    detail::read_holidays(c);
    if (c.issues.errors()) return false;
    c.issues.guard("rodada.csv", 0, [&] {
        if (!c.calendar.is_business(c.today)) throw std::invalid_argument("a data da carteira, " + c.data.date + ", nao e dia util");
    });
    if (c.issues.errors()) return false;
    detail::read_credit(c);
    detail::read_funding(c);
    detail::read_market_files(c);
    return c.issues.errors() == 0;
}

}  // namespace qf::xa::book_io
