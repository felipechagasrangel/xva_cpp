#pragma once
// TRADES DA PASTA: trades.csv (uma linha por trade), medias.csv e extinguishers.csv -> GenericTrade.
// A tabela de produtos, com as colunas que cada um usa, está em product_columns. Coluna preenchida que o produto não usa é erro.

#include <functional>
#include <set>

#include "qf/xasset/book_io/leg_files.hpp"
#include "qf/xasset/cds.hpp"
#include "qf/xasset/commodity.hpp"

namespace qf::xa::book_io {
namespace detail {

// Colunas de cada produto, além de trade, netting_set e produto. "?" no fim: opcional
inline const std::map<std::string, std::string>& product_columns() {
    static const std::string base = "lado ativo quantidade vencimento ", asian = "media_inicio? media_fim? liquidacao? cambio_fixo? ptax? ";
    static const std::map<std::string, std::string> v{
        {"swap", "ativo?"}, {"cap_floor", ""},
        {"ndf", base + "strike fixing liquidacao? cambio_fixo?"}, {"call", base + "strike fixing liquidacao? cambio_fixo?"}, {"put", base + "strike fixing liquidacao? cambio_fixo?"},
        {"ndf_media", base + "strike " + asian}, {"call_media", base + "strike " + asian}, {"put_media", base + "strike " + asian},
        {"ndf_media_flutuante", base + "fixing media_inicio? media_fim?"}, {"call_media_flutuante", base + "fixing media_inicio? media_fim?"}, {"put_media_flutuante", base + "fixing media_inicio? media_fim?"},
        {"collar", base + "strike strike2 fixing"}, {"call_spread", base + "strike strike2 fixing"}, {"put_spread", base + "strike strike2 fixing"},
        {"digital_call", base + "strike fixing"}, {"digital_put", base + "strike fixing"},
        {"call_knock_in", base + "strike fixing barreira barreira_tipo observacao tocou?"}, {"put_knock_in", base + "strike fixing barreira barreira_tipo observacao tocou?"},
        {"call_knock_out", base + "strike fixing barreira barreira_tipo observacao tocou?"}, {"put_knock_out", base + "strike fixing barreira barreira_tipo observacao tocou?"},
        {"call_americana", base + "strike fixing"}, {"put_americana", base + "strike fixing"},
        {"call_lookback", base + "strike? fixing observacao extremo?"}, {"put_lookback", base + "strike? fixing observacao extremo?"},
        {"cds", base + "strike quebra_conjunta?"}};
    return v;
}
inline const std::vector<std::string>& trade_columns() {
    static const std::vector<std::string> v{"lado", "ativo", "quantidade", "strike", "strike2", "fixing", "vencimento", "media_inicio", "media_fim", "barreira", "barreira_tipo", "tocou",
        "observacao", "extremo", "liquidacao", "cambio_fixo", "ptax", "quebra_conjunta"};
    return v;
}
inline void check_columns(const Row& r, const std::string& product) {
    std::istringstream s(product_columns().at(product));
    std::set<std::string> used;
    for (std::string k; s >> k;) {
        const bool optional = k.back() == '?';
        if (optional) k.pop_back();
        else r.need(k);
        used.insert(k);
    }
    for (const auto& k : trade_columns())
        if (r.has(k) && !used.count(k)) throw std::invalid_argument("o produto " + product + " nao usa a coluna '" + k + "', e ela veio com '" + r.text(k) + "'");
}

// O número publicado de um ativo num dia já passado (day <= 0, contado de hoje)
inline double published(const Case& c, const std::string& asset, int day) {
    const auto v = c.data.fixings.find(asset, day);
    if (!v) throw std::invalid_argument("falta em fixings.csv o valor de " + asset + " em " + iso(c.calendar.add(c.today, day)) + ", que ja fixou");
    return *v;
}
// Preenche os fixings já acontecidos dos fluxos. Commodity em reais = preço em US$ x PTAX do mesmo dia
inline void fill_fixings(const Case& c, GenericTrade& t) {
    const auto& m = c.data.market;
    auto day = [](double x) { return static_cast<int>(std::lround(x * kDaysPerYear)); };
    auto value = [&](const std::string& asset, const std::string& per, int d) {
        const auto& s = m.scalars[m.scalar(asset)];
        if (!m.commodities.count(asset)) return published(c, asset, d);
        const double usd = published(c, s.drift.foreign, d);
        return per.empty() ? usd * published(c, s.jumps_with, d) : usd;
    };
    for (GenericFlow& f : t.flows) {
        if (f.scalar.empty() || !f.credit.empty()) continue;
        for (AverageFixing& q : f.average)
            if (day(q.t) <= 0 && !q.value) {
                q.value = value(f.scalar, f.per, day(q.t));
                if (!f.per.empty() && f.ratio_fx == RatioFx::Daily) q.per_value = value(f.per, "", day(q.t));
            }
        const int last = day(f.average.empty() ? f.t_fix.value_or(f.t_pay) : f.average.back().t);
        if (!f.per.empty() && f.ratio_fx != RatioFx::Daily && !f.per_fixing && last <= 0) f.per_fixing = value(f.per, "", last);
        if (f.t_fix && day(*f.t_fix) <= 0 && !f.fixing) f.fixing = value(f.scalar, f.per, day(*f.t_fix));
    }
}

// As datas da média: todos os dias úteis de media_inicio a media_fim, ou as linhas de medias.csv
inline std::vector<AverageFixing> read_average(Case& c, const Row& r, const std::vector<const Row*>& rows) {
    std::vector<AverageFixing> a;
    if (r.has("media_inicio") != r.has("media_fim")) throw std::invalid_argument("preencha media_inicio e media_fim, ou nenhuma das duas");
    if (r.has("media_inicio")) {
        if (!rows.empty()) throw std::invalid_argument("a media veio nas colunas media_inicio e media_fim e tambem em medias.csv: use um dos dois");
        const long from = business_day(c, "trades.csv", r, "media_inicio"), to = business_day(c, "trades.csv", r, "media_fim");
        const int n = c.calendar.between(from, to) + 1;
        if (n < 1) throw std::invalid_argument("media_fim antes de media_inicio");
        const int first = c.calendar.between(c.today, from);
        for (int k = 0; k < n; ++k) a.push_back({(first + k) / double(kDaysPerYear), 1.0 / n, {}, {}});
        return a;
    }
    if (rows.empty()) throw std::invalid_argument("sem as datas da media: preencha media_inicio e media_fim, ou medias.csv");
    double sum = 0.0;
    for (const Row* q : rows) {
        const long d = q->day("data");
        if (!c.calendar.is_business(d)) throw std::invalid_argument("medias.csv:" + std::to_string(q->line) + ": " + q->text("data") + " nao e dia util");
        a.push_back({c.years(d), q->positive("peso"), {}, {}}), sum += a.back().weight;
    }
    if (std::fabs(sum - 1.0) > 1e-6) throw std::invalid_argument("os pesos em medias.csv somam " + num(sum) + ", e deviam somar 1");
    return a;
}

// Tudo o que não é swap, cap nem floor. Devolve o tamanho em reais
inline double build_single(Case& c, const Row& r, const std::string& p, const std::vector<const Row*>& averages, GenericTrade& t) {
    const auto& m = c.data.market;
    const std::string id = r.need("trade");
    std::string asset = r.need("ativo");
    const double q = (r.one_of("lado", {"compra", "venda"}) == "compra" ? 1.0 : -1.0) * r.positive("quantidade");
    const long pay = business_day(c, "trades.csv", r, "vencimento");
    const double T = c.years(pay);
    auto starts = [&](const char* s) { return p.compare(0, std::string(s).size(), s) == 0; };
    auto has = [&](const char* s) { return p.find(s) != std::string::npos; };
    if (p == "cds") {
        if (!m.credits.count(asset)) throw std::invalid_argument("a referencia " + asset + " nao esta em cds.csv");
        const double spread = r.positive("strike"), joint = r.number("quebra_conjunta", 0.0);
        if (spread > 0.50) throw std::invalid_argument("spread " + r.text("strike") + ": 200 bp se escreve 0.02");
        if (!(joint >= 0.0 && joint <= 1.0)) throw std::invalid_argument("quebra_conjunta entre 0 e 1");
        t = cds_on(id, m, asset, q, spread, c.calendar.between(c.today, pay), joint);
        const auto& i = m.credits.at(asset);
        return std::fabs(q) * (i.pair.empty() ? 1.0 : m.scalars[m.scalar(i.pair)].S0);
    }
    const bool goods = m.commodities.count(asset + "BRL") > 0;
    if (goods) asset += "BRL";
    const auto x = std::find_if(m.scalars.begin(), m.scalars.end(), [&](const auto& s) { return s.name == asset; });
    if (x == m.scalars.end() || asset == "IPCA" || (m.commodities.count(asset) && !goods)) throw std::invalid_argument("o ativo " + r.text("ativo") + " nao esta em ativos.csv, moedas.csv nem commodities.csv");
    const double S = x->S0, size = starts("digital_") ? std::fabs(q) : std::fabs(q) * S;
    const bool average = has("_media"), floating = has("_flutuante"), call = starts("call") || starts("digital_call");
    double fix = 0.0;
    if (r.has("fixing")) {
        const long d = business_day(c, "trades.csv", r, "fixing");
        if (d > pay) throw std::invalid_argument("o fixing vem depois do vencimento");
        fix = c.years(d);
    }
    const auto dates = average ? read_average(c, r, averages) : std::vector<AverageFixing>{};
    if (average && dates.back().t > (floating ? fix : T) + 1e-9) throw std::invalid_argument(floating ? "a media termina depois do fixing" : "a media termina depois do vencimento");
    if (r.has("strike")) (void)r.positive("strike");
    if (r.has("strike2")) (void)r.positive("strike2");
    const double K = r.number("strike", 0.0), K2 = r.number("strike2", 0.0);
    auto sane = [&](const char* what, double k, double level) {
        if (k > 0.0 && (k < 0.2 * level || k > 5.0 * level)) c.issues.warn("trades.csv", r.line, std::string(what) + " " + num(k) + " longe do preco de hoje, " + num(level) + ". Confira a moeda e a unidade");
    };
    if (goods) {
        static const std::set<std::string> known{"ndf", "call", "put", "ndf_media", "call_media", "put_media"};
        if (!known.count(p)) throw std::invalid_argument("commodity aceita ndf, call, put, ndf_media, call_media e put_media");
        const std::string& how = r.one_of("liquidacao", {"reais", "dolar", "fixo"});
        CommodityDeal d;
        d.pair = asset, d.pay = starts("ndf") ? CommodityPay::Forward : call ? CommodityPay::Call : CommodityPay::Put;
        d.fx = how == "reais" ? CommodityFx::Composite : how == "dolar" ? CommodityFx::Dollar : CommodityFx::Quanto;
        d.K = K, d.t_fix = fix, d.T_pay = T, d.quantity = q, d.average = dates;
        if (r.has("cambio_fixo") != (how == "fixo")) throw std::invalid_argument("cambio_fixo vai junto com liquidacao fixo, e so com ela");
        if (how == "fixo") d.fixed_fx = r.positive("cambio_fixo");
        if (average && how != "fixo") d.final_ptax = r.one_of("ptax", {"diaria", "final"}) == "final";
        else if (r.has("ptax")) throw std::invalid_argument("ptax so vale em media com liquidacao reais ou dolar");
        sane("strike", K, how == "reais" ? S : S / m.scalars[m.scalar(x->jumps_with)].S0);
        // os dias da média que já fixaram, na unidade que commodity_trade espera (commodity.hpp)
        const bool brl = d.fx == CommodityFx::Composite && !d.final_ptax, daily = d.fx == CommodityFx::Dollar && !d.final_ptax;
        for (auto& a : d.average)
            if (const int n = static_cast<int>(std::lround(a.t * kDaysPerYear)); n <= 0) {
                const double usd = published(c, r.text("ativo"), n), X = brl || daily ? published(c, x->jumps_with, n) : 1.0;
                a.value = brl ? usd * X : usd;
                if (daily) a.per_value = X;
            }
        t = commodity_trade(id, d);
        return size;
    }
    if (r.has("liquidacao") || r.has("cambio_fixo") || r.has("ptax")) throw std::invalid_argument("liquidacao, cambio_fixo e ptax so valem em commodity");
    sane("strike", K, S), sane("strike2", K2, S);
    if (p == "ndf") t = forward_on(id, "DI", asset, K, fix, T, q);
    else if (p == "ndf_media") t = asian_forward_on(id, "DI", asset, K, dates, T, q);
    else if (p == "call_media" || p == "put_media") t = asian_option_on(id, "DI", asset, K, dates, T, q, call);
    else if (p == "ndf_media_flutuante") t = asian_floating_forward_on(id, "DI", asset, fix, dates, T, q);
    else if (floating) t = asian_floating_option_on(id, "DI", asset, fix, dates, T, q, call);
    else if (p == "collar" || has("_spread")) {
        if (!(K2 > K)) throw std::invalid_argument("strike2 precisa ser maior que strike");
        t = p == "collar" ? collar_on(id, "DI", asset, K, K2, fix, T, q) : spread_on(id, "DI", asset, K, K2, fix, T, q, call);
    } else if (starts("digital_")) t = digital_on(id, "DI", asset, K, fix, T, q, call);
    else if (has("_americana")) t = american_on(id, "DI", asset, K, fix, T, q, call);
    else if (has("_lookback")) {
        const bool daily = r.one_of("observacao", {"continua", "diaria"}) == "diaria";
        const double seen = r.has("extremo") ? r.positive("extremo") : 0.0;
        t = lookback_on(id, "DI", asset, r.has("strike") ? std::optional<double>(K) : std::nullopt, daily, fix, T, q, call, seen);
    } else if (has("_knock_")) {
        const double H = r.positive("barreira");
        const bool up = r.one_of("barreira_tipo", {"alta", "baixa"}) == "alta", daily = r.one_of("observacao", {"continua", "diaria"}) == "diaria", touched = r.flag("tocou", false);
        sane("barreira", H, S);
        if (!touched && fix > 0.0 && (up ? S >= H : S <= H)) throw std::invalid_argument("o preco de hoje, " + num(S) + ", ja passou da barreira, e tocou nao esta como sim. Confira barreira_tipo");
        t = european_on(id, "DI", asset, K, fix, T, q, call);
        t.flows[0].barrier = Barrier{H, up, has("_knock_in"), daily, touched};
    } else t = european_on(id, "DI", asset, K, fix, T, q, call);
    fill_fixings(c, t);
    return size;
}

// Curvas de que o trade precisa, para saber se elas chegam até o vencimento
inline std::set<std::string> curves_of(const GenericMarket& m, const GenericTrade& t) {
    std::set<std::string> o{"DI"};
    auto asset = [&](const std::string& a) {
        if (!a.empty()) o.insert(m.scalars[m.scalar(a)].drift.foreign);
        if (m.commodities.count(a)) o.insert("USD");
    };
    for (const auto& f : t.flows) o.insert(f.curve), asset(f.scalar), asset(f.per);
    for (const auto& f : t.floats) o.insert(f.curve), asset(f.scalar);
    return o;
}
}  // namespace detail

inline void read_trades(Case& c, std::map<std::string, gmc::RatedSet>& sets) {
    using namespace detail;
    Table t, legs, flows, avg, ext;
    LegBook book;
    read_table(t, c.folder, "trades.csv", {"trade", "netting_set", "produto"}, trade_columns(), true, c.issues);
    read_legs(c, legs, flows, book);
    read_table(avg, c.folder, "medias.csv", {"trade", "data", "peso"}, {}, false, c.issues);
    read_table(ext, c.folder, "extinguishers.csv", {"trade", "referencia"}, {"quebra_conjunta", "recuperacao", "salto_dolar"}, false, c.issues);
    std::map<std::string, std::vector<const Row*>> average;
    for (const Row& r : avg.rows) c.issues.guard(avg.file, r.line, [&] { average[r.need("trade")].push_back(&r); });
    std::map<std::string, const Row*> stop;
    for (const Row& r : ext.rows)
        c.issues.guard(ext.file, r.line, [&] {
            if (!stop.emplace(r.need("trade"), &r).second) throw std::invalid_argument("trade repetido");
        });
    std::vector<std::string> products;
    for (const auto& [name, cols] : product_columns()) products.push_back(name), (void)cols;
    std::set<std::string> seen;
    for (const Row& r : t.rows)
        c.issues.guard(t.file, r.line, [&] {
            LoadedTrade o;
            o.id = r.need("trade"), o.set = r.need("netting_set"), o.line = r.line;
            if (!seen.insert(o.id).second) throw std::invalid_argument("trade repetido " + o.id);
            o.product = r.one_of("produto", products);
            const auto ns = sets.find(o.set);
            if (ns == sets.end()) throw std::invalid_argument("o netting set " + o.set + " nao esta em netting_sets.csv");
            check_columns(r, o.product);
            const bool swap = o.product == "swap", multi = swap || o.product == "cap_floor";
            long last = 0;
            if (multi) {
                const auto b = book.find(o.id);
                if (b == book.end()) throw std::invalid_argument("trade " + o.id + ": sem linhas em pernas.csv");
                const std::string pair = r.has("ativo") ? r.text("ativo") : "USDBRL";
                if (swap && b->second.size() != 2) throw std::invalid_argument("trade " + o.id + ": swap pede duas pernas, e veio com " + std::to_string(b->second.size()));
                o.trade.id = o.id;
                std::set<std::string> sides;
                bool ok = true;
                for (auto& [name, l] : b->second) {
                    l.used = true;
                    ok = c.issues.guard(legs.file, l.row->line, [&] {
                        const std::string& type = l.row->one_of("tipo", leg_types());
                        if ((type.compare(0, 4, "cap_") == 0 || type.compare(0, 6, "floor_") == 0) == swap) throw std::invalid_argument("trade " + o.id + ": perna " + type + " num produto " + o.product);
                        BuiltLeg g = build_leg(c, o.id, l, pair);
                        sides.insert(l.row->text("lado")), last = std::max(last, g.last), o.notional_brl = std::max(o.notional_brl, g.notional_brl);
                        for (auto& f : g.trade.flows) o.trade.flows.push_back(f);
                        for (auto& f : g.trade.cdi) o.trade.cdi.push_back(f);
                        for (auto& f : g.trade.floats) o.trade.floats.push_back(f);
                        if (g.last > c.today) o.legs.push_back({name + ":" + g.type, std::move(g.trade)});
                    }) && ok;
                }
                if (!ok) return;
                if (swap && sides.size() != 2) throw std::invalid_argument("trade " + o.id + ": um swap tem uma perna que recebe e uma que paga");
            } else {
                last = c.calendar.adjust(r.day("vencimento"));
            }
            if (last <= c.today) {
                c.issues.warn(t.file, r.line, "trade " + o.id + " ja venceu, e fica de fora (o pagamento de hoje nao conta)");
                average.erase(o.id), stop.erase(o.id);
                return;
            }
            const auto rows = average.count(o.id) ? average.at(o.id) : std::vector<const Row*>{};
            average.erase(o.id);
            if (!rows.empty() && o.product.find("_media") == std::string::npos) throw std::invalid_argument("trade " + o.id + ": tem datas em medias.csv, e o produto " + o.product + " nao e sobre media");
            if (!multi) o.notional_brl = build_single(c, r, o.product, rows, o.trade);
            for (const auto& name : curves_of(c.data.market, o.trade)) {
                const auto it = c.curve_days.find(name);
                if (it != c.curve_days.end() && it->second < c.calendar.between(c.today, last)) throw std::invalid_argument("trade " + o.id + " vence em " + iso(last) + ", e a curva " + name + " termina em " + iso(c.calendar.add(c.today, it->second)));
            }
            if (const auto e = stop.find(o.id); e != stop.end()) {
                const Row& q = *e->second;
                stop.erase(e);
                c.issues.guard(ext.file, q.line, [&] {
                    if (o.trade.reference) throw std::invalid_argument("CDS nao combina com extinguisher");
                    Extinguisher x;
                    x.recovery = q.number("recuperacao", 0.0), x.joint = q.number("quebra_conjunta", 0.0);
                    if (!(x.recovery >= 0.0 && x.recovery <= 1.0 && x.joint >= 0.0 && x.joint <= 1.0)) throw std::invalid_argument("recuperacao e quebra_conjunta entre 0 e 1");
                    if (q.text("referencia") == "cliente") {
                        if (q.has("quebra_conjunta") || q.has("salto_dolar")) throw std::invalid_argument("quebra_conjunta e salto_dolar so valem para um terceiro");
                    } else {
                        x.rating = q.need("referencia"), x.name = "terceiro " + x.rating + "/" + num(x.joint) + "/" + q.text("salto_dolar");
                        if (!c.data.hazard.count(x.rating)) throw std::invalid_argument("referencia '" + x.rating + "': escreva cliente, ou um rating de credito.csv");
                        x.hazard = c.data.hazard.at(x.rating);
                        if (q.has("salto_dolar")) x.fx_jump = {"USDBRL", q.number("salto_dolar")};
                    }
                    o.trade.extinguisher = x;
                });
            }
            ns->second.set.trades.push_back(o.trade);
            c.trades.push_back(std::move(o));
        });
    for (const auto& [id, list] : book)
        if (!seen.count(id)) c.issues.error(legs.file, list.front().second.row ? list.front().second.row->line : 0, "o trade " + id + " nao esta em trades.csv");
    for (const auto& [id, rows] : average)
        if (!seen.count(id)) c.issues.error(avg.file, rows.front()->line, "o trade " + id + " nao esta em trades.csv");
    for (const auto& [id, row] : stop)
        if (!seen.count(id)) c.issues.error(ext.file, row->line, "o trade " + id + " nao esta em trades.csv");
}

}  // namespace qf::xa::book_io
