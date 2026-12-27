#pragma once
// =============================================================================
//  Commodity cotada em dólar, liquidada em reais (docs/conceitos/commodities.md)
// =============================================================================
//
// O fator simulado é o preço EM REAIS,  C = c X  (c em US$, X = USDBRL). Ele se comporta como uma moeda: a "taxa" y
// é a que faz o termo reproduzir a curva futura em US$,
//
//     F_c(T) = c exp( int_0^T (f_USD - y) )     =>     y = f_USD - d ln F_c / dT          (curve_from_forwards com dom = USD)
//     F_C(T) = C P_y(T) / P_DI(T) = F_c(T) F_X(T)
//
// e C P_y / B é martingal, sem nada novo no motor. y tem vol zero: a curva futura se move em paralelo com c.
//
//     vol_C^2 = vol_c^2 + vol_X^2 + 2 rho vol_c vol_X,        rho = corr(c, X)
//
// CÂMBIO DO CONTRATO (CommodityFx). Com A = c(t_fix), ou a média de c:
//     Composite   strike em R$        f(A X)               PTAX de cada dia: a média é de C.  PTAX final: RatioFx::Inside
//     Dollar      strike em US$       f(A) X               PTAX final: Outside.  De cada dia: f = soma de peso (c - K) X = C - K X, em duas
//                                                          pernas no termo e RatioFx::Daily na opção
//     Quanto      strike em US$       f(A) x câmbio fixo   RatioFx::Fixed
// Se o dólar salta no default, C salta junto (ScalarRiskFactors::jumps_with).

#include <cctype>

#include "qf/xasset/currency.hpp"

namespace qf::xa::gmc {

struct NewCommodity {
    std::string code, name, unit;        // "BRENT", "Petroleo Brent", "barril"
    double spot_usd = 0.0, vol = 0.0;    // US$ por unidade; vol do preço em US$
    std::vector<ForwardQuote> futures;   // US$ por unidade
    std::map<std::string, double> corr;  // do preço em US$ com "USDBRL", "DI#0" ou outra commodity ("SOJA")
};

inline GenericMarket add_commodity(GenericMarket m, const NewCommodity& c, const std::string& usd = "USD", const std::string& usdbrl = "USDBRL") {
    const std::string who = "commodity " + c.code;
    if (c.code.size() < 2 || c.code.size() > 12 || !std::all_of(c.code.begin(), c.code.end(), [](unsigned char x) { return std::isupper(x) || std::isdigit(x); }))
        throw std::invalid_argument(who + ": o codigo usa de 2 a 12 letras maiusculas ou numeros");
    if (!(c.spot_usd > 0.0 && c.vol > 0.0) || c.futures.empty()) throw std::invalid_argument(who + ": informe spot_usd, vol e pelo menos um future");
    const ScalarRiskFactors X = m.scalars[m.scalar(usdbrl)];
    const auto given = c.corr.find(usdbrl);
    if (given == c.corr.end()) throw std::invalid_argument(who + ": informe a correlacao com o " + usdbrl + " (0 vale, se for a escolha)");
    for (const auto& [k, r] : c.corr)
        if (!(std::fabs(r) < 1.0)) throw std::invalid_argument(who + ": correlacao invalida com " + k);
    const double rho = given->second, sc = c.vol, sx = X.vol;
    auto composite = [&](double x) { return std::sqrt(sc * sc + x * x + 2.0 * rho * sc * x); };
    const double s = composite(sx);

    NewCurrency o;
    o.pair = c.code + "BRL", o.curve = c.code, o.S0 = c.spot_usd * X.S0, o.vol = s, o.via = usdbrl;
    o.corr[usdbrl] = (sc * rho + sx) / s;
    for (const auto& [k, r] : c.corr) {
        if (k == usdbrl) continue;
        const auto other = m.commodities.find(k + "BRL");
        if (other != m.commodities.end()) {  // outra commodity em US$, que no motor também está em reais
            const auto& b = m.scalars[m.scalar(k + "BRL")];
            const double B = b.vol, sb = other->second.vol_usd, with_b = (sb * r + sx * rho) / B;
            o.corr[b.name] = (sc * with_b + sx * m.corr.rho(usdbrl, b.name)) / s;
        } else {
            o.corr[k] = (sc * r + sx * m.corr.rho(usdbrl, k)) / s;
        }
    }
    double last = 0.0;
    for (const auto& q : c.futures) last = std::max(last, q.years);
    std::vector<double> y = curve_from_forwards(m, usd, c.spot_usd, c.futures);
    m = add_currency(std::move(m), o, std::move(y));
    ScalarRiskFactors& C = m.scalars.back();
    C.jumps_with = usdbrl;
    if (!X.vol_shape.values.empty()) {  // a vol do dólar muda com o prazo: a do preço em reais também
        std::vector<double> v;
        for (std::size_t b = 0; b < X.vol_steps(); ++b) v.push_back(composite(X.sigma(b)));
        set_vol_term(C, X.vol_shape.edges, v);
    }
    m.commodities[o.pair] = {c.name.empty() ? c.code : c.name, c.unit.empty() ? "unidade" : c.unit, c.spot_usd, c.vol, last};
    return m;
}

// Preço futuro em US$ para T, como o motor o vê
inline double future_usd(const GenericMarket& m, const std::string& pair, double T, const std::string& usd = "USD") {
    const double c = m.scalars[m.scalar(pair)].S0 / m.scalars[m.scalar(m.scalars[m.scalar(pair)].jumps_with)].S0;
    return c * std::exp((zero_rate(m, usd, T) - zero_rate(m, m.scalars[m.scalar(pair)].drift.foreign, T)) * T);
}

// Vol do preço em US$ e correlação dele com o dólar, recuperadas dos fatores em reais
struct DollarPrice {
    double vol = 0.0, corr = 0.0, cov = 0.0;  // cov = corr vol vol_X
};
inline DollarPrice commodity_corr(const GenericMarket& m, const std::string& pair) {
    const auto& C = m.scalars[m.scalar(pair)];
    const auto& X = m.scalars[m.scalar(C.jumps_with)];
    const double both = m.corr.rho(C.name, X.name) * C.vol * X.vol;
    DollarPrice o;
    o.cov = both - X.vol * X.vol;
    o.vol = std::sqrt(C.vol * C.vol + X.vol * X.vol - 2.0 * both);
    o.corr = X.vol > 0.0 ? o.cov / (o.vol * X.vol) : 0.0;
    return o;
}
// Termo (`average` vazio, fixa em t_fix) ou NDF asiático. `quantity` > 0: compramos.
//   strike em R$    quantity (C - K)         asiático: K contra a média de C = c x PTAX
//   strike em US$   quantity (c - K) X       asiático: cada dia da média com a PTAX do próprio dia. Dia já fixado: `value` em US$
//                                            e a PTAX em `per_value`, como na opção
inline GenericTrade commodity_forward(std::string id, const std::string& dom, const std::string& pair, const std::string& usdbrl, double K, bool strike_in_usd,
                                      double t_fix, std::vector<AverageFixing> average, double T_pay, double quantity) {
    auto leg = [&](const std::string& asset, double strike, double q) {
        return average.empty() ? forward_on(id, dom, asset, strike, t_fix, T_pay, q) : asian_forward_on(id, dom, asset, strike, average, T_pay, q);
    };
    if (!strike_in_usd) return leg(pair, K, quantity);
    const auto usd = average;
    auto fixed = [&](bool price) {  // o que já fixou, em R$: preço x PTAX numa perna, PTAX na outra
        for (std::size_t j = 0; j < usd.size(); ++j) {
            if (usd[j].value.has_value() != usd[j].per_value.has_value()) throw std::invalid_argument(id + ": media ja iniciada com strike em US$ pede o preco e a PTAX de cada dia");
            if (usd[j].value) average[j].value = (price ? *usd[j].value : 1.0) * *usd[j].per_value, average[j].per_value.reset();
        }
    };
    fixed(true);
    GenericTrade t = leg(pair, 0.0, quantity);
    fixed(false);
    for (auto& f : leg(usdbrl, 0.0, -quantity * K).flows) t.flows.push_back(std::move(f));
    std::erase_if(t.flows, [](const auto& f) { return f.amount == 0.0; });
    return t;
}

enum class CommodityFx { Composite, Dollar, Quanto };
enum class CommodityPay { Forward, Call, Put };
struct CommodityDeal {
    std::string pair, usdbrl = "USDBRL", dom = "DI";
    CommodityPay pay = CommodityPay::Forward;
    CommodityFx fx = CommodityFx::Composite;
    double K = 0.0, t_fix = 0.0, T_pay = 0.0, quantity = 0.0;  // quantity > 0: compramos
    std::vector<AverageFixing> average;                        // vazio: um fixing só, em t_fix. Na razão (ver GenericFlow::per), valores em US$; e a PTAX em per_value, se for a de cada dia
    bool final_ptax = false;                                   // a média em US$ é convertida pela PTAX do último dia
    double fixed_fx = 0.0;                                     // Quanto: R$ por US$
};
inline GenericTrade commodity_trade(std::string id, const CommodityDeal& d) {
    const bool forward = d.pay == CommodityPay::Forward, call = d.pay == CommodityPay::Call, quanto = d.fx == CommodityFx::Quanto, usd = d.fx == CommodityFx::Dollar;
    if (quanto != (d.fixed_fx > 0.0)) throw std::invalid_argument(id + ": cambio fixo > 0 no quanto, e so nele");
    if (d.final_ptax && (quanto || d.average.empty())) throw std::invalid_argument(id + ": PTAX final so existe na media de composite ou de strike em US$");
    if (!quanto && !d.final_ptax) {
        if (forward) return commodity_forward(std::move(id), d.dom, d.pair, d.usdbrl, d.K, usd, d.t_fix, d.average, d.T_pay, d.quantity);
        if (!usd && !d.average.empty()) return asian_option_on(std::move(id), d.dom, d.pair, d.K, d.average, d.T_pay, d.quantity, call);
        if (!usd) {
            GenericTrade t = option_on(std::move(id), d.dom, d.pair, d.K, d.T_pay, d.quantity, call);
            t.flows[0].t_fix = d.t_fix;
            return t;
        }
    }
    const double q = d.quantity * (quanto ? d.fixed_fx : 1.0);
    GenericFlow f{d.dom, d.T_pay, q, d.pair, {}, {}, !forward, forward ? 0.0 : d.K, call};
    f.average = d.average, f.per = d.usdbrl;
    if (d.average.empty()) f.t_fix = d.t_fix;
    f.ratio_fx = quanto ? RatioFx::Fixed : !usd ? RatioFx::Inside : d.average.empty() || d.final_ptax ? RatioFx::Outside : RatioFx::Daily;
    GenericTrade t;
    t.id = std::move(id);
    if (forward && d.K != 0.0) {
        if (usd) t.flows.push_back({d.dom, d.T_pay, -q * d.K, d.usdbrl, d.average.empty() ? d.t_fix : d.average.back().t, {}});
        else t.flows.push_back({d.dom, d.T_pay, -q * d.K, "", {}, {}});
    }
    t.flows.push_back(std::move(f));
    return t;
}
// Preço futuro no quanto: E[ c(T) ] pago em reais. Difere do futuro pela correlação com o dólar
inline double quanto_future(const GenericMarket& m, const std::string& pair, double T) { return future_usd(m, pair, T) * std::exp(-commodity_corr(m, pair).cov * T); }

// ---- arquivo ------------------------------------------------------------------
// CSV: commodity,item,chave,valor
//   name, unit   texto (sem virgula)
//   spot_usd     US$ por unidade. Cotação em centavos: divida por 100 antes
//   future       chave = anos; US$ por unidade
//   vol          do preço em US$ (a dos preços: CVA e FVA);  vol_hist: a histórica, para o PFE (sem ela, vale `vol`)
//   corr         chave = USDBRL (obrigatória), DI#0, ... ou outra commodity já lida. As que faltam passam pelo dólar
struct FileCommodity {
    NewCommodity quote;
    double vol_hist = 0.0;  // 0: o arquivo não traz
};
inline std::vector<FileCommodity> read_commodities(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("commodities: nao abri " + path);
    std::vector<FileCommodity> rows;
    std::string line;
    bool header = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (!header) { header = true; continue; }
        const auto f = split_csv(line);
        try {
            if (f.size() != 4) throw std::invalid_argument("colunas");
            auto it = std::find_if(rows.begin(), rows.end(), [&](const auto& r) { return r.quote.code == f[0]; });
            if (it == rows.end()) rows.push_back({}), it = rows.end() - 1, it->quote.code = f[0];
            NewCommodity& c = it->quote;
            if (f[1] == "name") { c.name = f[3]; continue; }
            if (f[1] == "unit") { c.unit = f[3]; continue; }
            const double v = std::stod(f[3]);
            if (!std::isfinite(v)) throw std::invalid_argument("numero");
            if (f[1] == "spot_usd") c.spot_usd = v;
            else if (f[1] == "future") c.futures.push_back({std::stod(f[2]), v});
            else if (f[1] == "vol") c.vol = v;
            else if (f[1] == "vol_hist") it->vol_hist = v;
            else if (f[1] == "corr") c.corr[f[2]] = v;
            else throw std::invalid_argument("item");
        } catch (const std::exception&) {
            throw std::invalid_argument("commodities: linha invalida: " + line);
        }
    }
    if (rows.empty()) throw std::invalid_argument("commodities: arquivo vazio: " + path);
    return rows;
}
inline GenericMarket add_commodities(GenericMarket m, const std::string& path, bool historical = false) {
    for (auto& [c, hist] : read_commodities(path)) {
        if (historical && hist != 0.0) c.vol = hist;
        m = add_commodity(std::move(m), c);
    }
    return m;
}

}  // namespace qf::xa::gmc
