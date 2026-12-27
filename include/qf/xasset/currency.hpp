#pragma once
// =============================================================================
//  Moedas sem curva de juros própria (docs/conceitos/moedas_sem_curva.md)
// =============================================================================
//
// O câmbio XXXBRL precisa de  drift = r_BRL - r_XXX.  Sem a curva de XXX, o r_XXX sai do mercado que existir:
//
//   1. termo contra o real     F(T) = S P_XXX(T) / P_DI(T)     =>  f_XXX = f_DI  - d ln F / dT      curve_from_forwards
//   2. termo contra o dólar    F(T) = X P_USD(T) / P_XXX(T)    =>  f_XXX = f_USD + d ln F / dT      curve_from_usd_forwards
//      (cotado em XXX por USD, como USDMXN)
//   3. nada                    f_XXX = f_USD + diferença suposta: premissa, a aprovar e a estressar    curve_over_usd
//
// Nos três casos o resultado é uma curva IMPLÍCITA no câmbio, já com a base da moeda dentro: a certa para apreçar o
// par, e não uma curva de juros local. Ela entra no motor com vol ZERO: a taxa de XXX é determinística. O par continua
// martingal (S P_XXX / B), com a taxa do DI estocástica no drift. O que se perde é só a vol da taxa de XXX.
//
//   auto f = curve_from_usd_forwards(m, "USD", 18.4, {{0.25, 18.6}, {1.0, 19.3}});
//   m = add_currency(m, {"MXNBRL", "MXN", 5.65 / 18.4, 0.14, {{"USDBRL", 0.45}}}, f);
//   // a sensibilidade ao drift já sai do motor: resultado.dcva.curve[m.curve("MXN")]

#include <fstream>
#include <map>

#include "qf/xasset/data.hpp"
#include "qf/xasset/generic_mc.hpp"

namespace qf::xa::gmc {

struct ForwardQuote {
    double years = 0.0, price = 0.0;
};

namespace detail_ccy {
// Inclinação de ln F por balde mensal: constante entre dois vencimentos cotados e, depois do último, igual à última.
inline std::vector<double> forward_slope(double spot, std::vector<ForwardQuote> q, std::size_t M) {
    if (!(spot > 0.0) || q.empty()) throw std::invalid_argument("moeda: pede spot > 0 e pelo menos uma cotacao a termo");
    std::sort(q.begin(), q.end(), [](const auto& a, const auto& b) { return a.years < b.years; });
    auto lnF = [&](double t) {
        double t0 = 0.0, y0 = std::log(spot), slope = 0.0;
        for (const auto& x : q) {
            const double y = std::log(x.price);
            slope = (y - y0) / (x.years - t0);
            if (t <= x.years) return y0 + slope * (t - t0);
            t0 = x.years, y0 = y;
        }
        return y0 + slope * (t - t0);
    };
    double before = 0.0;
    for (const auto& x : q) {
        if (!(x.price > 0.0 && x.years > before)) throw std::invalid_argument("moeda: termo com preco ou prazo invalido");
        before = x.years;
    }
    std::vector<double> s(M);
    for (std::size_t j = 0; j < M; ++j) s[j] = 12.0 * (lnF((j + 1) / 12.0) - lnF(j / 12.0));
    return s;
}
inline std::vector<double> forwards_of(const GenericMarket& m, const std::string& name) {
    const CurveRiskFactors& c = m.curves[m.curve(name)];
    if (!c.derived()) return c.f0;
    std::vector<double> f = m.curves[m.base_of(m.curve(name))].f0;
    f.resize(std::min(f.size(), c.spread.size()));
    for (std::size_t j = 0; j < f.size(); ++j) f[j] += c.spread[j];
    return f;
}
}  // namespace detail_ccy

// 1. `spot` e `q` em BRL por XXX. `dom` é a curva em que o termo se apreça (DI).
inline std::vector<double> curve_from_forwards(const GenericMarket& m, const std::string& dom, double spot, const std::vector<ForwardQuote>& q) {
    std::vector<double> f = detail_ccy::forwards_of(m, dom);
    const auto s = detail_ccy::forward_slope(spot, q, f.size());
    for (std::size_t j = 0; j < f.size(); ++j) f[j] -= s[j];
    return f;
}
// 2. `spot` e `q` em XXX por USD. `usd` precisa ser a curva que aprecia o USDBRL (cupom cambial), para o par fechar.
inline std::vector<double> curve_from_usd_forwards(const GenericMarket& m, const std::string& usd, double spot, const std::vector<ForwardQuote>& q) {
    std::vector<double> f = detail_ccy::forwards_of(m, usd);
    const auto s = detail_ccy::forward_slope(spot, q, f.size());
    for (std::size_t j = 0; j < f.size(); ++j) f[j] += s[j];
    return f;
}
// 3. `diff`: taxa de XXX menos a do dólar, contínua ao ano. Moeda atrelada ao dólar: 0. Senão, a diferença de juros
//    básicos ou de inflação esperada.
inline std::vector<double> curve_over_usd(const GenericMarket& m, const std::string& usd, double diff) {
    std::vector<double> f = detail_ccy::forwards_of(m, usd);
    for (double& v : f) v += diff;
    return f;
}

// XXXBRL = USDBRL / USDXXX: vol do par, e correlação dele com qualquer fator Y a partir das duas pernas
struct CrossVol {
    double vol = 0.0, w_usd = 0.0, w_xxx = 0.0;  // dW do par = w_usd dW(USDBRL) - w_xxx dW(USDXXX)
    double corr(double rho_usdbrl, double rho_usdxxx) const { return w_usd * rho_usdbrl - w_xxx * rho_usdxxx; }
};
inline CrossVol cross_vol(double vol_usdbrl, double vol_usdxxx, double rho) {
    CrossVol c;
    c.vol = std::sqrt(vol_usdbrl * vol_usdbrl + vol_usdxxx * vol_usdxxx - 2.0 * rho * vol_usdbrl * vol_usdxxx);
    if (!(c.vol > 0.0)) throw std::invalid_argument("moeda: vol do par cruzado nula");
    c.w_usd = vol_usdbrl / c.vol, c.w_xxx = vol_usdxxx / c.vol;
    return c;
}

struct NewCurrency {
    std::string pair, curve;             // "MXNBRL", "MXN"
    double S0 = 0.0, vol = 0.0;          // BRL por XXX; vol lognormal
    std::map<std::string, double> corr;  // com os fatores que já existem ("USDBRL", "DI#0")
    // Quem falta em `corr` passa pelo dólar: rho(par, Y) = rho(par, via) rho(via, Y). Dada só a correlação com `via`, a
    // matriz é sempre válida. Zero no lugar disso seria impossível: dois pares muito ligados ao dólar se movem juntos.
    std::string via = "USDBRL";
};

// Junta a curva (vol zero) e o par ao mercado. Faça depois de calibrar juros e USDBRL.
inline GenericMarket add_currency(GenericMarket m, const NewCurrency& c, std::vector<double> f0) {
    if (!(c.S0 > 0.0 && c.vol > 0.0)) throw std::invalid_argument("moeda " + c.pair + ": pede spot e vol positivos");
    for (const auto& x : m.curves)
        if (x.name == c.curve) throw std::invalid_argument("moeda: a curva " + c.curve + " ja existe");
    for (const auto& x : m.scalars)
        if (x.name == c.pair) throw std::invalid_argument("moeda: o par " + c.pair + " ja existe");
    CurveRiskFactors k;
    k.name = c.curve;
    k.vol = {std::vector<double>(f0.size(), 0.0)};
    k.f0 = std::move(f0);
    std::vector<std::string> names(m.corr.size());
    for (const auto& [n, i] : m.corr.index()) names[i] = n;
    const std::size_t n0 = names.size(), n = n0 + 2;
    for (const auto& [who, r] : c.corr)
        if (std::find(names.begin(), names.end(), who) == names.end() || !(std::fabs(r) < 1.0)) throw std::invalid_argument("moeda " + c.pair + ": correlacao invalida com " + who);
    names.push_back(k.factor_name(0)), names.push_back(c.pair);
    const auto via = c.corr.find(c.via);
    std::vector<double> R(n * n, 0.0);
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = 0; j <= i; ++j) {
            double r = i == j ? 1.0 : 0.0;
            if (i != j && i < n0) r = m.corr.rho(names[i], names[j]);
            else if (i == n - 1 && j < n0) {
                const auto it = c.corr.find(names[j]);
                r = it != c.corr.end() ? it->second : via != c.corr.end() ? via->second * m.corr.rho(c.via, names[j]) : 0.0;
            }
            R[i * n + j] = R[j * n + i] = r;
        }
    try {
        (void)qf::xa::cholesky(R, n);
    } catch (const std::domain_error&) {
        throw std::invalid_argument("moeda " + c.pair + ": as correlacoes pedidas nao combinam com as que ja existem no mercado");
    }
    ScalarRiskFactors s;
    s.name = c.pair, s.S0 = c.S0, s.vol = c.vol, s.drift = RateDifferential(m.numeraire, c.curve);
    m.curves.push_back(std::move(k)), m.scalars.push_back(std::move(s));
    m.corr = CorrelationData(std::move(names), std::move(R));
    return m;
}

// taxa contínua média de hoje até T, da curva `name`
inline double zero_rate(const GenericMarket& m, const std::string& name, double T) {
    const auto f = detail_ccy::forwards_of(m, name);
    double y = 0.0;
    for (std::size_t j = 0; j / 12.0 < T; ++j) y += f[std::min(j, f.size() - 1)] * std::min(1.0 / 12.0, T - j / 12.0);
    return y / T;
}

// ---- arquivo ------------------------------------------------------------------
// CSV: moeda,item,chave,valor
//   spot         BRL por XXX (dispensado com usd_spot)
//   forward      chave = anos; BRL por XXX
//   usd_spot     XXX por USD: o spot do par vira USDBRL / usd_spot
//   usd_forward  chave = anos; XXX por USD
//   over_usd     taxa de XXX menos a do dólar, ao ano (premissa)
//   vol          vol do par contra o real (a dos preços: CVA e FVA)
//   vol_hist     a histórica, para o PFE. Sem ela, o PFE usa `vol`
//   corr         chave = fator (USDBRL, DI#0, outro par já lido). Os que faltam passam pelo USDBRL
inline std::string source_name(const std::string& kind) {
    return kind == "termo_brl" ? "termo contra o real" : kind == "termo_usd" ? "termo contra o dolar" : "PREMISSA sobre a curva do dolar";
}
struct CurrencyReport {
    std::string pair, source;  // de onde veio a curva
    double S0 = 0.0, vol = 0.0;
    double last_quote = 0.0;   // anos: depois disto o drift é extrapolado
};
// historical: o mercado é o do PFE, e vale `vol_hist`. A origem da taxa fica em m.currency_source.
inline GenericMarket add_currencies(GenericMarket m, const std::string& path, std::vector<CurrencyReport>* report = nullptr, bool historical = false, const std::string& usd = "USD", const std::string& usdbrl = "USDBRL") {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("moedas: nao abri " + path);
    struct Row { NewCurrency c; std::vector<ForwardQuote> fwd, usd_fwd; double usd_spot = 0.0, hist = 0.0; std::vector<double> over; };
    std::vector<std::pair<std::string, Row>> rows;
    std::string line;
    bool header = false;
    while (std::getline(in, line)) {
        if (line.empty() || line == "\r" || line[0] == '#') continue;
        if (!header) { header = true; continue; }
        const auto f = split_csv(line);
        if (f.size() != 4) throw std::invalid_argument("moedas: linha invalida: " + line);
        auto it = std::find_if(rows.begin(), rows.end(), [&](const auto& r) { return r.first == f[0]; });
        if (it == rows.end()) rows.push_back({f[0], {}}), it = rows.end() - 1;
        Row& r = it->second;
        try {
            const double v = std::stod(f[3]);
            if (f[1] == "spot") r.c.S0 = v;
            else if (f[1] == "forward") r.fwd.push_back({std::stod(f[2]), v});
            else if (f[1] == "usd_spot") r.usd_spot = v;
            else if (f[1] == "usd_forward") r.usd_fwd.push_back({std::stod(f[2]), v});
            else if (f[1] == "over_usd") r.over.push_back(v);
            else if (f[1] == "vol") r.c.vol = v;
            else if (f[1] == "vol_hist") r.hist = v;
            else if (f[1] == "corr") r.c.corr[f[2]] = v;
            else throw std::invalid_argument("item");
        } catch (const std::exception&) {
            throw std::invalid_argument("moedas: linha invalida: " + line);
        }
    }
    for (auto& [ccy, r] : rows) {
        const int sources = int(!r.fwd.empty()) + int(!r.usd_fwd.empty()) + int(!r.over.empty());
        if (sources != 1) throw std::invalid_argument("moeda " + ccy + ": informe exatamente uma fonte: forward, usd_forward ou over_usd");
        const double fx = m.scalars[m.scalar(usdbrl)].S0;
        if (r.usd_spot > 0.0) {
            const double s = fx / r.usd_spot;
            if (r.c.S0 > 0.0 && std::fabs(r.c.S0 / s - 1.0) > 0.005) throw std::invalid_argument("moeda " + ccy + ": spot e usd_spot nao fecham com o " + usdbrl);
            if (!(r.c.S0 > 0.0)) r.c.S0 = s;
        }
        if (historical && r.hist != 0.0) r.c.vol = r.hist;
        r.c.pair = ccy + "BRL", r.c.curve = ccy;
        CurrencyReport o{r.c.pair, "", r.c.S0, r.c.vol, 0.0};
        CurrencySource from;
        std::vector<double> f0;
        if (!r.fwd.empty()) f0 = curve_from_forwards(m, m.numeraire, r.c.S0, r.fwd), from.kind = "termo_brl";
        else if (!r.usd_fwd.empty()) f0 = curve_from_usd_forwards(m, usd, r.usd_spot, r.usd_fwd), from.kind = "termo_usd";
        else f0 = curve_over_usd(m, usd, r.over[0]), from.kind = "premissa";
        for (const auto& q : r.fwd) o.last_quote = std::max(o.last_quote, q.years);
        for (const auto& q : r.usd_fwd) o.last_quote = std::max(o.last_quote, q.years);
        o.source = source_name(from.kind), from.last_quote = o.last_quote;
        m = add_currency(std::move(m), r.c, std::move(f0));
        m.currency_source[r.c.pair] = from;
        if (report) report->push_back(std::move(o));
    }
    return m;
}

}  // namespace qf::xa::gmc
