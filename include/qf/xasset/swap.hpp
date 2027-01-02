#pragma once
// =============================================================================
//  Swap montado por pernas, com cronograma explícito, e o arquivo de mercado real
// =============================================================================
//
//  Cada perna tem o seu saldo N, que cai com a amortização. No período [S,E] ela paga em E:
//
//    Pre        N ((1+r)^tau - 1) + am                                       tau = dias úteis / 252
//    Cdi        N (CDI^leverage (1+r)^tau - 1) + am
//    Ipca       [ N ((1+r)^tau - 1) + am ] I(E)/I(início)                    principal corrigido
//    IpcaReset  N ((1+r)^tau I(E)/I(S) - 1) + am                             a correção é paga no período
//    Usd        [ N r alfa + am ] X(E)                                       alfa = dias corridos / 360
//    Sofr       [ N (SOFR + r alfa) + am ] X(E)                              tenor 1D ou Term
//
//  Não há troca de principal no início. O índice de IPCA é o da própria data (defasagem m-1 com índice
//  projetado, a mesma convenção da curva DAP). Períodos já pagos (E <= 0) só abatem o saldo.

#include <fstream>
#include <numeric>
#include <sstream>

#include "qf/xasset/generic_mc.hpp"

namespace qf::xa::gmc {

enum class LegKind { Pre, Cdi, Ipca, IpcaReset, Usd, Sofr };
inline constexpr const char* kLegKinds[] = {"pre", "cdi", "ipca", "ipca_reset", "usd", "sofr"};
inline LegKind leg_kind(const std::string& s) {
    for (int k = 0; k < 6; ++k)
        if (s == kLegKinds[k]) return static_cast<LegKind>(k);
    throw std::invalid_argument("perna desconhecida: " + s);
}

struct SwapLeg {
    LegKind kind = LegKind::Pre;
    double notional = 0.0;           // com sinal: + recebemos. Em moeda estrangeira nas pernas Usd e Sofr
    double rate = 0.0;               // taxa ou spread
    double leverage = 1.0;           // só Cdi
    std::string tenor = "1D";        // só Sofr
    double start = 0.0;              // anos de 252 dias; < 0: já iniciado
    std::vector<double> pay, amort;  // amort >= 0, soma o notional
    std::vector<double> alpha;       // dias corridos / 360 de cada período: Usd e Sofr
    // Só se já iniciado. Cdi e Sofr 1D: fator do período corrente até hoje, sem o spread e já com o % do CDI. Ipca: I(hoje)/I(início).
    // IpcaReset: I(hoje)/I(início do período corrente)
    double accrued = 1.0;
    std::optional<double> fixing;    // Term SOFR do período corrente
};

// Acrescenta a perna ao trade. Fatores usados: curvas "DI", "USD", "DAP", "SOFR"; escalares `pair` e "IPCA".
// `pair`: a moeda da perna Usd (taxa fixa em moeda estrangeira). SOFR só em dólar.
inline void add_leg(GenericTrade& t, const SwapLeg& l, const std::string& pair = "USDBRL") {
    auto bad = [&](const std::string& m) { return std::invalid_argument("Trade " + t.id + ": perna " + kLegKinds[int(l.kind)] + " " + m); };
    const std::size_t n = l.pay.size();
    const bool dollar = l.kind == LegKind::Usd || l.kind == LegKind::Sofr;
    if (l.kind == LegKind::Sofr && pair != "USDBRL") throw bad("so existe em dolar, e o trade e em " + pair);
    if (n == 0 || l.amort.size() != n || (dollar && l.alpha.size() != n)) throw bad("com cronograma incompleto");
    if (l.notional == 0.0 || !(l.accrued > 0.0) || !(1.0 + l.rate > 0.0)) throw bad("com notional, taxa ou acumulado invalido");
    const double sign = l.notional < 0.0 ? -1.0 : 1.0;
    double N = std::fabs(l.notional), S = l.start, paid = 0.0;
    for (double a : l.amort) {
        if (a < 0.0) throw bad("com amortizacao negativa");
        paid += a;
    }
    if (std::fabs(paid - N) > 1e-6 * N) throw bad("com amortizacao que nao soma o notional");
    std::size_t j0 = 0;
    for (; j0 < n && l.pay[j0] <= 0.0; ++j0) N -= l.amort[j0], S = l.pay[j0];
    if (j0 == n) throw bad("ja vencida");
    if (l.kind == LegKind::Cdi || l.kind == LegKind::Sofr) {
        const std::vector<double> pay(l.pay.begin() + long(j0), l.pay.end());
        std::vector<double> am(l.amort.begin() + long(j0), l.amort.end());
        am.back() += N - std::accumulate(am.begin(), am.end(), 0.0);  // centavos de arredondamento
        if (l.kind == LegKind::Cdi) {
            t.cdi.push_back({sign * N, pay, l.accrued, l.leverage, l.rate, CdiSpread::Compounded, S, am});
            return;
        }
        GenericFloatLeg f;
        f.curve = "SOFR", f.scalar = "USDBRL", f.notional = sign * N, f.tenor = l.tenor, f.pay_dates = pay, f.start = S;
        f.spread = l.rate, f.accrued = l.accrued, f.amort = am;
        f.alpha.assign(l.alpha.begin() + long(j0), l.alpha.end());
        if (S < 0.0 && tenor_months(l.tenor)) f.fixings = {l.fixing};
        t.floats.push_back(std::move(f));
        return;
    }
    for (std::size_t j = j0; j < n; S = l.pay[j], N -= l.amort[j], ++j) {
        const double E = l.pay[j], am = j + 1 == n ? N : l.amort[j];
        if (!(E > S)) throw bad("com datas nao crescentes");
        const double g = std::pow(1.0 + l.rate, E - S);
        if (l.kind == LegKind::Pre) {
            t.flows.push_back({"DI", E, sign * (N * (g - 1.0) + am), "", {}, {}});
        } else if (l.kind == LegKind::Usd) {
            t.flows.push_back({"DI", E, sign * (N * l.rate * l.alpha[j] + am), pair, {}, {}});
        } else {
            const bool reset = l.kind == LegKind::IpcaReset;
            const double base = reset ? S : l.start;  // de quando o índice conta
            GenericFlow f{"DI", E, sign * (reset ? N * g : N * (g - 1.0) + am), "IPCA", {}, {}};
            if (base > 0.0) f.t_fix = E, f.t_reset = base;
            else f.amount *= l.accrued;  // o índice de hoje é 1
            t.flows.push_back(f);
            if (reset) t.flows.push_back({"DI", E, sign * (am - N), "", {}, {}});
        }
    }
}

// Texto simples, um item por linha (dias úteis a partir de hoje):
//   swap ID
//   leg  sinal tipo notional taxa|par leverage tenor acumulado fixing|- inicio
//   flow pagamento amortizacao alfa
struct SwapText {
    std::string id, pair = "USDBRL";
    std::vector<SwapLeg> legs;
    std::optional<std::size_t> par;  // a perna cuja taxa zera o MtM
    std::map<std::string, double> extra;
    GenericTrade trade(double par_rate = 0.0) const {
        GenericTrade t;
        t.id = id;
        for (std::size_t k = 0; k < legs.size(); ++k) {
            SwapLeg l = legs[k];
            if (par == k) l.rate = par_rate;
            add_leg(t, l, pair);
        }
        return t;
    }
    double maturity() const {
        double m = 0.0;
        for (const auto& l : legs) m = std::max(m, l.pay.back());
        return m;
    }
};
inline std::vector<SwapText> read_swaps(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("nao abri " + path);
    std::vector<SwapText> out;
    std::string line, k;
    for (int row = 1; std::getline(in, line); ++row) {
        std::istringstream s(line);
        if (!(s >> k) || k[0] == '#') continue;
        auto bad = [&] { return std::invalid_argument(path + ": linha " + std::to_string(row) + " invalida"); };
        if (k == "swap") {
            out.emplace_back();
            s >> out.back().id;
        } else if (out.empty()) {
            throw bad();
        } else if (k == "leg") {
            SwapLeg l;
            std::string kind, rate, fix;
            double sign = 0.0, start = 0.0;
            s >> sign >> kind >> l.notional >> rate >> l.leverage >> l.tenor >> l.accrued >> fix >> start;
            if (!s || std::fabs(sign) != 1.0) throw bad();
            l.kind = leg_kind(kind), l.notional *= sign, l.start = start / kDaysPerYear;
            if (rate == "par") {
                if (out.back().par) throw std::invalid_argument("Swap " + out.back().id + ": so uma perna pode ficar sem taxa");
                out.back().par = out.back().legs.size();
            } else {
                l.rate = std::stod(rate);
            }
            if (fix != "-") l.fixing = std::stod(fix);
            out.back().legs.push_back(std::move(l));
        } else if (k == "flow") {
            double day = 0.0, am = 0.0, alpha = 0.0;
            s >> day >> am >> alpha;
            if (!s || out.back().legs.empty()) throw bad();
            auto& l = out.back().legs.back();
            l.pay.push_back(day / kDaysPerYear), l.amort.push_back(am), l.alpha.push_back(alpha);
        } else {  // rótulo e número, para quem gerou o arquivo
            double v = 0.0;
            if (!(s >> v)) throw bad();
            out.back().extra[k] = v;
        }
    }
    for (const auto& w : out)
        if (w.legs.size() != 2) throw std::invalid_argument("Swap " + w.id + ": informe duas pernas");
    return out;
}

struct MarketText {
    std::string date;
    GenericMarket market;  // "DI" (numerário), "USD", "DAP", "SOFR" = USD + diferença; "USDBRL" e "IPCA" (hoje = 1)
};
inline MarketText read_market(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("nao abri " + path);
    MarketText o;
    o.market.numeraire = "DI";
    std::vector<std::string> names;
    std::vector<double> corr;
    std::string line, k;
    while (std::getline(in, line)) {
        std::istringstream s(line);
        if (!(s >> k) || k[0] == '#') continue;
        auto numbers = [&] {
            std::vector<double> v;
            for (double x; s >> x;) v.push_back(x);
            if (!s.eof()) throw std::invalid_argument(path + ": numero invalido em " + k);
            return v;
        };
        std::string a, b;
        if (k == "date") s >> o.date;
        else if (k == "vols") {  // vols historica | implicita [fatores que ficaram com a historica]
            s >> o.market.vol_source;
            if (o.market.vol_source != "historica" && o.market.vol_source != "implicita") throw std::invalid_argument(path + ": vols historica ou implicita");
            while (s >> a) o.market.vol_kept += (o.market.vol_kept.empty() ? "" : " ") + a;
        }
        else if (k == "scalar") {
            ScalarRiskFactors x;
            s >> x.name >> x.S0 >> x.vol >> a;
            x.drift = RateDifferential("DI", a);
            o.market.scalars.push_back(x);
        } else if (k == "source") {  // source PAR termo_brl|termo_usd|premissa ultimo_termo: moeda sem curva própria
            CurrencySource c;
            s >> a >> c.kind >> c.last_quote;
            if (!s || (c.kind != "termo_brl" && c.kind != "termo_usd" && c.kind != "premissa")) throw std::invalid_argument(path + ": source invalido: " + line);
            (void)o.market.scalar(a);
            o.market.currency_source[a] = c;
        } else if (k == "volterm") {  // volterm ATIVO sigma_1 T_1 sigma_2 T_2 ... sigma_n: vol por prazo, T em anos
            s >> a;
            const auto v = numbers();
            if (v.size() % 2 == 0) throw std::invalid_argument(path + ": volterm " + a + " pede sigma, prazo, sigma, ..., sigma");
            std::vector<double> edges, sigma;
            for (std::size_t i = 0; i < v.size(); ++i) (i % 2 ? edges : sigma).push_back(i % 2 ? std::round(12.0 * v[i]) / 12.0 : v[i]);
            set_vol_term(o.market.scalars.at(o.market.scalar(a)), std::move(edges), sigma);
        } else if (k == "curve") {
            CurveRiskFactors c;
            s >> c.name;
            c.f0 = numbers();
            o.market.curves.push_back(std::move(c));
        } else if (k == "vol") {
            s >> a;
            o.market.curves.at(o.market.curve(a)).vol.push_back(numbers());
        } else if (k == "spread") {
            s >> a >> b;
            o.market.curves.push_back(derived_curve(a, b, numbers()));
        } else if (k == "projection") {  // projection SOFR USD: curva com vol própria, só de projeção; a USD desconta os fluxos dela
            s >> a >> b;
            if (!s || b.empty()) throw std::invalid_argument(path + ": projection pede a curva e a do desconto");
            (void)o.market.curve(b);
            o.market.curves.at(o.market.curve(a)).discounted_by = b;
        } else if (k == "names") {
            while (s >> a) names.push_back(a);
        } else if (k == "corr") {
            const auto r = numbers();
            corr.insert(corr.end(), r.begin(), r.end());
        } else {
            throw std::invalid_argument(path + ": item desconhecido " + k);
        }
    }
    o.market.corr = CorrelationData(names, corr);
    return o;
}

// Junta o que `extra` tem e `m` não (curvas, ativos), com correlação zero entre os dois blocos. Curvas de
// `extra` que faltam entram com o último valor repetido até o prazo de `m`.
inline GenericMarket merge_market(GenericMarket m, const GenericMarket& extra) {
    const std::size_t M = m.curves.at(m.curve(m.numeraire)).f0.size();
    std::vector<std::string> names, old;
    for (const auto& [n, i] : m.corr.index()) names.push_back(n), (void)i;
    old = names;
    auto longer = [&](std::vector<double>& v) { if (v.size() < M) v.resize(M, v.back()); };
    auto has = [&](const std::string& n) {
        return std::any_of(m.curves.begin(), m.curves.end(), [&](const auto& c) { return c.name == n; }) ||
               std::any_of(m.scalars.begin(), m.scalars.end(), [&](const auto& x) { return x.name == n; });
    };
    std::vector<std::string> added;
    for (CurveRiskFactors c : extra.curves) {
        if (has(c.name)) continue;
        if (c.derived()) longer(c.spread); else longer(c.f0);
        for (std::size_t k = 0; k < c.vol.size(); ++k) longer(c.vol[k]), added.push_back(c.factor_name(k));
        m.curves.push_back(std::move(c));
    }
    for (const auto& x : extra.scalars)
        if (!has(x.name)) m.scalars.push_back(x), added.push_back(x.name);
    for (const auto& [pair, s] : extra.currency_source) m.currency_source.try_emplace(pair, s);
    for (const auto& [pair, s] : extra.commodities) m.commodities.try_emplace(pair, s);
    names.insert(names.end(), added.begin(), added.end());
    const std::size_t n = names.size(), n0 = old.size();
    std::vector<double> c(n * n, 0.0);
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = 0; j < n; ++j)
            c[i * n + j] = i == j ? 1.0 : i < n0 && j < n0 ? m.corr.rho(names[i], names[j]) : i >= n0 && j >= n0 ? extra.corr.rho(names[i], names[j]) : 0.0;
    m.corr = CorrelationData(names, std::move(c));
    return m;
}

}  // namespace qf::xa::gmc
