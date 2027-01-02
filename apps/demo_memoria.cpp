// Refaz um netting set de uma data do passado e escreve em JSON o que a memória de cálculo precisa.
// Quem chama é tools/memoria.py, que monta o Excel.
//
//   demo_memoria --date 2026-01-12 --set C1-NS1 --paths 1000 > memoria.json
#include <cstdio>
#include <exception>
#include <string>

#include "qf/xasset/audit.hpp"
#include "qf/xasset/explain_sample.hpp"

using namespace qf::xa::gmc;

static void list(const std::vector<double>& v) {
    for (std::size_t i = 0; i < v.size(); ++i) std::printf("%s%.15g", i ? "," : "[", v[i]);
    std::printf(v.empty() ? "[]" : "]");
}
static void matrix(const std::vector<std::vector<double>>& m) {
    for (std::size_t i = 0; i < m.size(); ++i) std::printf(i ? ",\n" : "["), list(m[i]);
    std::printf("]");
}
static void curve(const char* name, const StepCurve& c) {
    std::printf(",\"%s\":{\"edges\":", name), list(c.edges), std::printf(",\"values\":"), list(c.values), std::printf("}");
}
static std::string text(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if (static_cast<unsigned char>(c) >= 32) o += c;
    }
    return o + "\"";
}

static void number(const char* key, const std::optional<double>& v) {
    if (v) std::printf(",\"%s\":%.15g", key, *v);
    else std::printf(",\"%s\":null", key);
}
// Commodities em dólar do netting set: o que é cotado, para a planilha refazer preço e vol em reais
static void commodities(const GenericMarket& m, const GenericNettingSet& set) {
    std::printf(",\"commodities\":[");
    bool first = true;
    for (const auto& d : dollar_commodities(m)) {
        const auto &C = m.scalars[d.C], &X = m.scalars[d.X];
        double T = 0.0;
        for (const auto& t : set.trades)
            for (const auto& f : t.flows)
                if (f.scalar == C.name) T = std::max(T, f.t_pay);
        if (T == 0.0) continue;
        const auto& info = m.commodities.at(C.name);
        const DollarPrice usd = commodity_corr(m, C.name);
        std::printf("%s{\"pair\":%s,\"name\":%s,\"unit\":%s", first ? "" : ",", text(C.name).c_str(), text(info.name).c_str(), text(info.unit).c_str());
        number("usd", C.S0 / X.S0), number("fx", X.S0), number("price", C.S0), number("maturity", T), number("future", future_usd(m, C.name, T)), number("last_quote", info.last_quote);
        number("vol_usd", usd.vol), number("vol_fx", X.vol), number("corr", usd.corr), number("vol", C.vol), std::printf("}");
        first = false;
    }
    std::printf("]");
}
// Fixings já conhecidos, trade a trade. Na commodity em reais, o valor é preço em US$ x PTAX: vão os dois, se vieram do arquivo oficial
static void fixings(const Snapshot& s, const GenericNettingSet& set) {
    std::printf(",\"fixings\":[");
    bool first = true;
    auto row = [&](const std::string& trade, const char* use, const std::string& asset, const std::string& per, double at, double weight, double value) {
        const int day = s.day + static_cast<int>(std::lround(at * kDaysPerYear));
        const auto& a = s.market.scalars[s.market.scalar(asset)];
        const bool commodity = s.market.commodities.count(asset) > 0;
        const auto price = s.fixings.find(commodity ? a.drift.foreign : asset, day), ptax = commodity && per.empty() ? s.fixings.find(a.jumps_with, day) : std::nullopt;
        std::printf("%s{\"trade\":%s,\"use\":\"%s\",\"asset\":%s,\"date\":%s,\"weight\":%.15g,\"value\":%.15g,\"official\":%s", first ? "" : ",", text(trade).c_str(), use,
                    text(commodity && !per.empty() ? a.drift.foreign + " em US$" : asset).c_str(), text(sample::DailyBooks::date_of(day)).c_str(), weight, value, price ? "true" : "false");
        number("usd", ptax ? price : std::nullopt), number("ptax", ptax), std::printf("}");
        first = false;
    };
    for (const auto& t : set.trades)
        for (const auto& f : t.flows) {
            for (const auto& q : f.average)
                if (q.value) {
                    row(t.id, "média", f.scalar, f.per, q.t, q.weight, *q.value);
                    if (q.per_value) row(t.id, "PTAX do dia", f.per, "", q.t, q.weight, *q.per_value);
                }
            if (f.fixing) row(t.id, "fixing", f.scalar, f.per, *f.t_fix, 1.0, *f.fixing);
            if (f.reset_fixing) row(t.id, "início do período", f.scalar, f.per, *f.t_reset, 1.0, *f.reset_fixing);
            if (f.per_fixing) row(t.id, "câmbio final", f.per, "", f.average.empty() ? f.t_fix.value_or(f.t_pay) : f.average.back().t, 1.0, *f.per_fixing);
        }
    std::printf("]");
}

// A vol de cada opção, com smile: a do modelo vezes a razão do strike
static void smile(const Snapshot& s, const GenericNettingSet& set) {
    std::printf(",\"smile\":[");
    bool first = true;
    for (const auto& t : set.trades)
        for (const auto& f : t.flows)
            if (const auto v = s.market.smiles.empty() ? std::nullopt : strike_vol(s.market, f)) {
                std::printf("%s{\"trade\":%s,\"asset\":%s,\"strike\":%.15g,\"years\":%.15g,\"atm\":%.15g,\"scale\":%.15g}", first ? "" : ",", text(t.id).c_str(), text(smile_point(s.market, f)->key).c_str(), v->strike, v->years, v->atm, v->scale);
                first = false;
            }
    std::printf("]");
}

static int run(int argc, char** argv) {
    std::string date, set;
    std::size_t paths = 1000;
    std::uint64_t seed = 7;
    sample::DailyFiles files;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (i + 1 >= argc) throw std::invalid_argument("falta o valor de " + a);
        const std::string v = argv[++i];
        if (a == "--date") date = v;
        else if (a == "--set") set = v;
        else if (a == "--paths") paths = std::stoul(v);
        else if (a == "--market-seed") seed = std::stoull(v);
        else if (a == "--currencies") files.currencies = v;
        else if (a == "--commodities") files.commodities = v;
        else if (a == "--fixings") files.fixings = v;
        else if (a == "--smile") files.smile = v;
        else throw std::invalid_argument("opcoes: --date AAAA-MM-DD  --set ID  --paths N  --market-seed N  --currencies ARQ.csv  --commodities ARQ.csv  --fixings ARQ.csv  --smile ARQ.csv");
    }
    // No demo, "carregar o mercado e os trades daquela noite" é sortear os dias até chegar nela. No trabalho, leia o arquivo.
    sample::DailyBooks world({5, 4, 3, 4}, seed, files);
    world.add_initial_margin();
    Snapshot s = world.now();
    while (s.date < date) s = world.next();
    if (s.date != date) throw std::invalid_argument("sem rodada em " + date);
    const GenericConfig cfg = sample::daily_config(paths);
    for (const auto& b : s.books)
        for (const auto& n : b.sets) {
            if (n.set.id != set) continue;
            const AuditRun a = audit_run(s, n, cfg);
            std::printf("{\"date\":%s,\"portfolio\":%s,\"set\":%s,\"rating\":%s,\"paths\":%zu,\"seed\":%llu", text(date).c_str(), text(b.id).c_str(),
                        text(set).c_str(), text(n.rating).c_str(), paths, static_cast<unsigned long long>(cfg.seed));
            std::printf(",\"lgd\":%.15g,\"own_lgd\":%.15g,\"t\":", a.curves.lgd[0], a.curves.own.lgd), list(a.r.t);
            std::printf(",\"currencies\":[");
            bool first = true;
            for (const auto& [pair, from] : s.market.currency_source) {
                double T = 0.0;
                for (const auto& t : n.set.trades)
                    for (const auto& f : t.flows)
                        if (f.scalar == pair) T = std::max(T, f.t_pay);
                if (T == 0.0) continue;
                const auto& x = s.market.scalars[s.market.scalar(pair)];
                std::printf("%s{\"pair\":%s,\"source\":%s,\"last_quote\":%.15g,\"maturity\":%.15g,\"spot\":%.15g,\"rate\":%.15g}", first ? "" : ",", text(pair).c_str(),
                            text(from.kind).c_str(), from.last_quote, T, x.S0, zero_rate(s.market, x.drift.foreign, T));
                first = false;
            }
            std::printf("]");
            commodities(s.market, n.set), fixings(s, n.set), smile(s, n.set);
            curve("hazard", a.curves.hazard[0]), curve("own_hazard", a.curves.own.hazard);
            curve("borrow", a.curves.fund.borrow), curve("lend", a.curves.fund.lend);
            curve("col_rec", a.curves.col_rec), curve("col_post", a.curves.col_post);
            std::printf(",\"result\":{\"cva\":%.15g,\"dva\":%.15g,\"fca\":%.15g,\"fba\":%.15g,\"fva\":%.15g,\"colva\":%.15g,\"mva\":%.15g}", a.r.cva, a.r.dva, a.r.fca,
                        a.r.fba, a.r.fva, a.r.colva, a.r.mva);
            if (n.set.margin) {  // o perfil, e a média de cada período já em reais de hoje, com a parte remunerada
                const InitialMargin q = normalized(*n.set.margin);
                std::printf(",\"margin\":{\"currency\":%s,\"t\":", text(q.pair.empty() ? "BRL" : q.pair.substr(0, 3)).c_str()), list(q.t);
                std::printf(",\"amount\":"), list(q.amount), std::printf(",\"paid\":"), list(q.remuneration);
                std::printf(",\"today\":"), list(a.r.sets[0].im), std::printf(",\"today_paid\":"), list(a.r.sets[0].im_paid), std::printf("}");
            }
            std::printf(",\n\"discount\":"), matrix(a.discount), std::printf(",\n\"value\":"), matrix(a.value), std::printf(",\n\"csa\":[");
            for (std::size_t g = 0; g < a.groups.size(); ++g) {
                const auto& c = a.groups[g].second;
                std::printf("%s{\"name\":%s,\"threshold_cpty\":%.15g,\"threshold_own\":%.15g,\"mta_cpty\":%.15g,\"mta_own\":%.15g,\"mpor_days\":%d,\"reuse\":%s,\"balance\":",
                            g ? "," : "", text(a.groups[g].first).c_str(), c.threshold_cpty, c.threshold_own, c.mta_cpty, c.mta_own, c.mpor_days,
                            c.rehypothecation ? "true" : "false");
                matrix(a.balance[g]), std::printf("}");
            }
            std::printf("]}\n");
            return 0;
        }
    throw std::invalid_argument("sem o netting set " + set + " em " + date);
}

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "erro: %s\n", e.what());
        return 1;
    }
}
