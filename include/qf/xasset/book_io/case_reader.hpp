#pragma once
// A PASTA INTEIRA: netting sets, trades e a prova final, que é montar cada trade no motor e calcular o MtM dele.

#include "qf/xasset/book_io/market_files.hpp"
#include "qf/xasset/book_io/trade_files.hpp"

namespace qf::xa::book_io {
namespace detail {

inline double threshold(const Row& r, const std::string& column) {
    if (r.need(column) == "nunca") return kNeverPosts;  // este lado não entrega colateral
    const double v = r.number(column);
    if (!(v >= 0.0)) throw std::invalid_argument("coluna '" + column + "': em reais, >= 0, ou nunca");
    return v;
}

inline const std::map<std::string, int> kMarginFrequency{{"diaria", 1}, {"semanal", 5}, {"quinzenal", 10}, {"mensal", gmc::kDaysPerBucket}};  // dias úteis entre chamadas

inline void read_sets(Case& c, std::map<std::string, RatedSet>& sets, std::vector<std::pair<std::string, std::string>>& order) {
    Table t;
    const std::vector<std::string> terms{"threshold_cliente", "threshold_nosso", "mta_cliente", "mta_nosso", "mpor_dias", "frequencia_margem", "reuso", "valor_independente", "arredondamento", "saldo_colateral"};
    std::vector<std::string> optional = terms;
    optional.insert(optional.end(), {"limite_pfe", "salto_dolar"});
    read_table(t, c.folder, "netting_sets.csv", {"netting_set", "carteira", "rating", "lgd", "csa"}, optional, true, c.issues);
    for (const Row& r : t.rows)
        c.issues.guard(t.file, r.line, [&] {
            RatedSet n;
            n.set.id = r.need("netting_set"), n.rating = r.need("rating");
            if (sets.count(n.set.id)) throw std::invalid_argument("netting set repetido " + n.set.id);
            if (n.rating == "PROPRIO" || !c.data.hazard.count(n.rating)) throw std::invalid_argument("o rating " + n.rating + " nao esta em credito.csv");
            n.set.lgd = r.number("lgd");
            if (!(n.set.lgd > 0.0 && n.set.lgd <= 1.0)) throw std::invalid_argument("lgd entre 0 e 1 (60% se escreve 0.6). LGD = 1 - recuperacao");
            r.need("csa");
            if (r.flag("csa", false)) {
                Csa k;
                k.threshold_cpty = threshold(r, "threshold_cliente"), k.threshold_own = threshold(r, "threshold_nosso");
                if (!k.client_posts() && !k.we_post()) throw std::invalid_argument("CSA em que ninguem entrega colateral: escreva csa = nao");
                k.mta_cpty = r.number("mta_cliente"), k.mta_own = r.number("mta_nosso");
                k.independent_amount = r.number("valor_independente", 0.0), k.rounding = r.number("arredondamento", 0.0);
                const double days = r.number("mpor_dias");
                if (days != std::floor(days) || days < 0.0 || days > 60.0) throw std::invalid_argument("mpor_dias: dias uteis, de 0 a 60");
                k.mpor_days = static_cast<int>(days);
                const std::string& often = r.need("frequencia_margem");
                const auto f = kMarginFrequency.find(often);
                if (f == kMarginFrequency.end()) throw std::invalid_argument("frequencia_margem '" + often + "'. Use diaria, semanal, quinzenal ou mensal");
                k.margin_frequency_days = f->second;
                r.need("reuso"), k.rehypothecation = r.flag("reuso", true);
                k.validate();
                n.set.csa = k;
                if (r.has("saldo_colateral")) n.set.balance = r.number("saldo_colateral");
            } else {
                for (const auto& k : terms)
                    if (r.has(k)) throw std::invalid_argument("csa = nao, mas a coluna '" + k + "' esta preenchida");
            }
            if (r.has("salto_dolar")) {
                n.set.fx_jump = {"USDBRL", r.number("salto_dolar")};
                if (std::fabs(n.set.fx_jump.size) > 1.0) throw std::invalid_argument("salto_dolar " + r.text("salto_dolar") + ": 20% se escreve 0.2");
            }
            if (r.has("limite_pfe")) c.data.pfe_limit[n.set.id] = r.positive("limite_pfe");
            order.push_back({r.need("carteira"), n.set.id});
            sets.emplace(n.set.id, std::move(n));
        });
}

// margem_inicial.csv: a margem inicial que NÓS postamos. Cada valor vale da sua data até a data seguinte, e o último até o fim da carteira
inline void read_margins(Case& c, std::map<std::string, RatedSet>& sets) {
    Table t;
    read_table(t, c.folder, "margem_inicial.csv", {"netting_set", "data", "margem_postada", "moeda", "remuneracao_bp"}, {}, false, c.issues);
    std::map<std::string, std::pair<int, std::set<std::string>>> seen;  // primeira linha e moedas de cada netting set
    std::set<std::string> broken;  // um erro por netting set: as linhas seguintes dependem da que falhou
    for (const Row& r : t.rows)
        c.issues.guard(t.file, r.line, [&] {
            const std::string &id = r.need("netting_set"), &ccy = r.need("moeda");
            const auto it = sets.find(id);
            if (it == sets.end()) throw std::invalid_argument("o netting set " + id + " nao esta em netting_sets.csv");
            if (!broken.insert(id).second) return;
            auto& [line, currencies] = seen[id];
            const bool first = currencies.empty();
            if (first) line = r.line, it->second.set.margin.emplace();
            currencies.insert(ccy);
            if (currencies.size() > 1) throw std::invalid_argument("netting set " + id + " com mais de uma moeda: converta o perfil para uma so");
            auto& m = *it->second.set.margin;
            m.pair = ccy == "BRL" ? "" : ccy + "BRL";
            const long day = business_day(c, t.file, r, "data");
            if (first && day != c.today) throw std::invalid_argument("a primeira data do netting set " + id + " precisa ser a data da rodada, " + iso(c.today));
            if (!first && c.years(day) <= m.t.back()) throw std::invalid_argument("data repetida ou fora de ordem no netting set " + id);
            const double amount = r.number("margem_postada"), bp = r.number("remuneracao_bp");
            if (!(amount >= 0.0)) throw std::invalid_argument("margem_postada: o que nos postamos, >= 0. A margem recebida do cliente ainda nao entra");
            if (std::fabs(bp) > 3000.0) throw std::invalid_argument("remuneracao de " + r.text("remuneracao_bp") + " bp: alta demais. E o spread sobre a curva livre de risco, e nao a taxa inteira");
            if (bp != 0.0 && std::fabs(bp) < 0.2) c.issues.warn(t.file, r.line, "remuneracao de " + r.text("remuneracao_bp") + " bp: a coluna e em bp (0,80% se escreve 80)");
            m.t.push_back(c.years(day)), m.amount.push_back(amount), m.remuneration.push_back(1e-4 * bp);
            broken.erase(id);
        });
    if (c.issues.errors()) return;
    for (const auto& [id, q] : seen)
        c.issues.guard(t.file, q.first, [&, name = id] {
            const auto& m = *sets.at(name).set.margin;
            if (!m.pair.empty() && std::none_of(c.data.market.scalars.begin(), c.data.market.scalars.end(), [&](const auto& x) { return x.name == m.pair; }))
                throw std::invalid_argument("a moeda " + *q.second.begin() + " nao esta no mercado da rodada");
        });
}
// Depois dos trades: o motor aceita o perfil, e ele não passa do fim da carteira
inline void check_margin(Case& c, const RatedSet& n) {
    if (!n.set.margin || n.set.trades.empty()) return;
    c.issues.guard("margem_inicial.csv", 0, [&] {
        gmc::GenericConfig cfg = c.config;
        cfg.n_paths = 2, cfg.pfe = false;
        const auto engine = gmc::set_engine(c.data, c.data.market, n.rating, n.set, cfg);
        const double end = engine.nodes().back() / double(gmc::kDaysPerYear);
        const auto& m = *n.set.margin;
        for (std::size_t k = 0; k < m.t.size(); ++k)
            if (m.amount[k] > 0.0 && m.t[k] >= end) throw std::invalid_argument("netting set " + n.set.id + ": margem postada a partir de " + iso(c.calendar.add(c.today, static_cast<int>(std::lround(m.t[k] * gmc::kDaysPerYear)))) + ", depois do ultimo vencimento da carteira");
    });
}
}  // namespace detail

// MtM de hoje de um trade sozinho, em reais. Não simula: com 2 cenários, só a primeira data é lida
inline double trade_mtm(const Case& c, const gmc::GenericTrade& t, const std::string& rating) {
    gmc::GenericNettingSet s;
    s.id = t.id, s.trades = {t};
    gmc::GenericConfig cfg = c.config;
    cfg.n_paths = 2, cfg.pfe = false;
    return gmc::set_engine(c.data, c.data.market, rating, s, cfg).dump_path(0).mtm[0];
}

struct TradeValue {
    double mtm = 0.0;
    std::vector<double> legs;
};
// Lê e confere tudo. Com `values`, guarda o MtM de cada trade, que a conferência calcula de qualquer forma
inline void load_case(Case& c, const std::string& folder, std::vector<TradeValue>* values = nullptr) {
    c.folder = folder;
    if (!std::filesystem::is_directory(folder)) return c.issues.error(folder, 0, "a pasta nao existe");
    static const std::set<std::string> known{"rodada.csv", "feriados.csv", "curvas.csv", "ativos.csv", "vols_curvas.csv", "vols_ativos.csv", "correlacoes.csv", "vols_curvas_pfe.csv",
        "vols_ativos_pfe.csv", "correlacoes_pfe.csv", "moedas.csv", "commodities.csv", "cds.csv", "smile.csv", "fixings.csv", "credito.csv", "funding.csv", "netting_sets.csv", "trades.csv",
        "pernas.csv", "fluxos.csv", "medias.csv", "extinguishers.csv", "margem_inicial.csv", "referencia.csv", "referencia_perfis.csv", "referencia_perfis_carteira.csv"};
    for (const auto& f : std::filesystem::directory_iterator(folder))
        if (f.path().extension() == ".csv" && !known.count(f.path().filename().string())) c.issues.warn(f.path().filename().string(), 0, "arquivo que o formato nao conhece: foi ignorado");
    if (!read_market_side(c)) return c.issues.warn("trades.csv", 0, "nao foi lido: conserte primeiro os erros da rodada e do mercado");
    std::map<std::string, gmc::RatedSet> sets;
    std::vector<std::pair<std::string, std::string>> order;
    detail::read_sets(c, sets, order);
    detail::read_margins(c, sets);
    read_trades(c, sets);
    for (const auto& [book, id] : order) {
        const auto& n = sets.at(id);
        if (n.set.trades.empty()) {
            c.issues.warn("netting_sets.csv", 0, "netting set " + id + " sem trades vivos: fica de fora");
            continue;
        }
        if (!c.issues.errors()) detail::check_margin(c, n);
        auto& books = c.data.books;
        auto b = std::find_if(books.begin(), books.end(), [&, name = book](const auto& q) { return q.id == name; });
        if (b == books.end()) books.push_back({book, {}}), b = books.end() - 1;
        b->sets.push_back(n);
    }
    for (const auto& t : c.trades) {
        TradeValue v;
        c.issues.guard("trades.csv", t.line, [&] {
            const std::string& rating = sets.at(t.set).rating;
            v.mtm = trade_mtm(c, t.trade, rating);
            if (!std::isfinite(v.mtm)) throw std::invalid_argument("trade " + t.id + ": o MtM nao e um numero");
            for (const auto& [name, leg] : t.legs) v.legs.push_back(trade_mtm(c, leg, rating)), (void)name;
            if (std::fabs(v.mtm) > 0.5 * t.notional_brl)
                c.issues.warn("trades.csv", t.line, "trade " + t.id + ": MtM de " + num(std::round(v.mtm)) + ", ou " + num(std::round(100.0 * std::fabs(v.mtm) / t.notional_brl)) + "% do notional. Confira a moeda do notional, a taxa e o strike");
        });
        if (values) values->push_back(std::move(v));
    }
    if (c.trades.empty() && !c.issues.errors()) c.issues.error("trades.csv", 0, "nenhum trade vivo");
}

}  // namespace qf::xa::book_io
