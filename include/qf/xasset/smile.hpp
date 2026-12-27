#pragma once
// =============================================================================
//  Smile: a vol muda com o strike (docs/conceitos/smile.md)
// =============================================================================
//
// O arquivo traz a FORMA:   razão(K, T) = vol(K, T) / vol no dinheiro(T).   O NÍVEL continua sendo o do modelo.
// Cada opção é apreçada com a vol do modelo vezes a razão do strike dela, hoje e nos cenários (GenericFlow::vol_scale).
// Os cenários continuam sorteados com a vol no dinheiro.
//
// CONVENÇÕES
//   delta     do forward, de call, sem prêmio, em %:  N(d1)  =>  ln(K/F) = vol^2 T / 2 - vol sqrt(T) N^{-1}(delta)
//   strike    na moeda da cotação: R$ por dólar, US$ por barril
//   o forward que converte delta em strike é o do dia em que a superfície foi montada. Depois disso o STRIKE fica parado
//   (sticky strike): mexer no spot ou nos juros não muda a vol da opção, e o delta do AAD é igual ao bump.
//
// COMMODITY EM REAIS (composite, C = c X). Não há cotação: sai das duas. No ponto mais provável, um desvio k de ln C se
// divide entre c e X na proporção da covariância de cada um com C:
//     k_c = b k,  k_X = (1 - b) k,   b = cov(c, C) / var(C)
//     vol_C(K)^2 = vol_c(k_c)^2 + vol_X(k_X)^2 + 2 rho vol_c(k_c) vol_X(k_X)

#include <set>

#include "qf/xasset/commodity.hpp"

namespace qf::xa::gmc {

struct SmileQuote {
    double years = 0.0;
    bool delta = true;             // senão, strike
    double key = 0.0, vol = 0.0;   // delta em % ou strike; vol em decimal (0.16)
};
using SmileQuotes = std::map<std::string, std::vector<SmileQuote>>;  // "USDBRL", "EQ1" ou o código da commodity ("BRENT", em US$)

// CSV: ativo,anos,tipo,chave,vol     tipo = delta | strike.  Pelo menos 3 pontos por prazo, dos dois lados do forward
inline SmileQuotes read_smiles(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("smile: nao abri " + path);
    SmileQuotes o;
    std::string line;
    bool header = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (!header) { header = true; continue; }
        const auto f = split_csv(line);
        try {
            if (f.size() != 5 || f[0].empty() || (f[2] != "delta" && f[2] != "strike")) throw std::invalid_argument("colunas");
            const SmileQuote q{std::stod(f[1]), f[2] == "delta", std::stod(f[3]), std::stod(f[4])};
            if (!(q.years > 0.0 && q.key > 0.0 && q.vol > 0.0) || (q.delta && q.key >= 100.0)) throw std::invalid_argument("valor");
            if (q.vol > 3.0) throw std::invalid_argument("vol em decimal");
            o[f[0]].push_back(q);
        } catch (const std::exception&) {
            throw std::invalid_argument("smile: linha invalida (vol em decimal: 0.16 e nao 16): " + line);
        }
    }
    if (o.empty()) throw std::invalid_argument("smile: arquivo vazio: " + path);
    return o;
}

// Forward de um ativo do mercado, na moeda em que o smile dele é cotado
inline double smile_forward(const GenericMarket& m, const std::string& asset, double T) {
    if (m.commodities.count(asset + "BRL")) return future_usd(m, asset + "BRL", std::max(T, 1e-9));
    const auto& s = m.scalars[m.scalar(asset)];
    if (!s.drift.rate_differential || T <= 0.0) return s.S0 * std::exp(s.drift.mu * T);
    return s.S0 * std::exp((zero_rate(m, s.drift.dom, T) - zero_rate(m, s.drift.foreign, T)) * T);
}

inline SmileSurface make_smile(const GenericMarket& m, const std::string& asset, const std::vector<SmileQuote>& quotes) {
    SmileSurface o;
    o.spot = smile_forward(m, asset, 0.0);
    std::set<double> times;
    for (const auto& q : quotes) times.insert(q.years);
    for (const double T : times) {
        const double F = smile_forward(m, asset, T);
        char when[48];
        std::snprintf(when, sizeof when, " em %.3g anos: ", T);
        const std::string who = "smile de " + asset + when;
        std::map<double, double> by;  // ln(K/F) -> vol
        for (const auto& q : quotes)
            if (q.years == T) {
                const double sd = q.vol * std::sqrt(T), k = q.delta ? 0.5 * sd * sd - sd * qf::inverse_normal(0.01 * q.key) : std::log(q.key / F);
                if (!by.emplace(k, q.vol).second) throw std::invalid_argument(who + "ponto repetido");
            }
        if (by.size() < 3 || by.begin()->first >= 0.0 || by.rbegin()->first <= 0.0) throw std::invalid_argument(who + "pede 3 pontos ou mais, dos dois lados do forward");
        std::vector<double> k, v;
        for (const auto& [a, b] : by) k.push_back(a), v.push_back(b);
        // calls por unidade de forward: caem com o strike, e cada vez mais devagar. Senão, há lucro sem risco entre os strikes
        double before = -1.0, K0 = 0.0, c0 = 1.0;
        for (std::size_t j = 0; j < k.size(); ++j) {
            const double sd = v[j] * std::sqrt(T), d1 = -k[j] / sd + 0.5 * sd, K = std::exp(k[j]), c = aad::normal_cdf(d1) - K * aad::normal_cdf(d1 - sd), slope = (c - c0) / (K - K0);
            if (slope < before - 1e-6 || slope > 1e-6) {
                char at[48];
                std::snprintf(at, sizeof at, "%.4g", K * F);
                throw std::invalid_argument(who + "arbitragem entre strikes perto de " + at);
            }
            before = slope, K0 = K, c0 = c;
        }
        SmileSurface::Slice s;
        s.T = T, s.F = F, s.atm = SmileSurface::interpolate(k, v, 0.0);
        for (std::size_t j = 0; j < k.size(); ++j) s.x.push_back(k[j] / (s.atm * std::sqrt(T))), s.r.push_back(v[j] / s.atm);
        o.slices.push_back(std::move(s));
    }
    return o;
}

// Uma superfície só com o forward: razão 1 em todo strike
inline SmileSurface flat_smile(const GenericMarket& m, const std::string& asset, const std::vector<double>& times, double vol) {
    SmileSurface o;
    o.spot = smile_forward(m, asset, 0.0);
    for (double T : times) o.slices.push_back({T, smile_forward(m, asset, T), vol, {0.0}, {1.0}});
    return o;
}
inline SmileSurface composite_smile(const SmileSurface& c, const SmileSurface& X, double rho) {
    SmileSurface o;
    o.spot = c.spot * X.spot;
    std::set<double> times;
    for (const auto& s : c.slices) times.insert(s.T);
    for (const auto& s : X.slices) times.insert(s.T);
    for (const double T : times) {
        const double ac = c.atm(T), ax = X.atm(T), atm = std::sqrt(ac * ac + ax * ax + 2.0 * rho * ac * ax), b = ac * (ac + rho * ax) / (atm * atm);
        SmileSurface::Slice s;
        s.T = T, s.F = c.forward(T) * X.forward(T), s.atm = atm;
        for (int j = -12; j <= 12; ++j) {
            const double x = 0.25 * j, k = x * atm * std::sqrt(T);
            const double vc = ac * c.ratio(c.forward(T) * std::exp(b * k), T), vx = ax * X.ratio(X.forward(T) * std::exp((1.0 - b) * k), T);
            s.x.push_back(x), s.r.push_back(std::sqrt(vc * vc + vx * vx + 2.0 * rho * vc * vx) / atm);
        }
        o.slices.push_back(std::move(s));
    }
    return o;
}

// Monta as superfícies com os forwards de hoje. Chame depois de curvas, spots, moedas e commodities prontos, e a cada dia
inline GenericMarket add_smiles(GenericMarket m, const SmileQuotes& quotes) {
    m.smiles.clear();
    for (const auto& [asset, q] : quotes) {
        const bool commodity = m.commodities.count(asset + "BRL") > 0;
        if (m.commodities.count(asset)) throw std::invalid_argument("smile de " + asset + ": informe o da commodity em US$, pelo codigo dela. O do preco em reais e calculado");
        if (!commodity && std::none_of(m.scalars.begin(), m.scalars.end(), [&](const auto& s) { return s.name == asset; })) throw std::invalid_argument("smile de " + asset + ": o mercado de hoje nao tem esse ativo");
        m.smiles[asset] = make_smile(m, asset, q);
    }
    for (const auto& [pair, info] : m.commodities) {
        const auto& C = m.scalars[m.scalar(pair)];
        const std::string &code = C.drift.foreign, &fx = C.jumps_with;
        const auto c = m.smiles.find(code), X = m.smiles.find(fx);
        if (c == m.smiles.end() && X == m.smiles.end()) continue;
        const DollarPrice p = commodity_corr(m, pair);
        std::vector<double> times;
        for (const auto& s : (c == m.smiles.end() ? X : c)->second.slices) times.push_back(s.T);
        const SmileSurface one = c == m.smiles.end() ? flat_smile(m, code, times, p.vol) : c->second, two = X == m.smiles.end() ? flat_smile(m, fx, times, m.scalars[m.scalar(fx)].vol) : X->second;
        m.smiles[code] = one, m.smiles[pair] = composite_smile(one, two, p.corr);
    }
    return m;
}

// A vol que o motor usa numa opção, para mostrar na tela e na memória de cálculo
struct StrikeVol {
    double strike = 0.0, years = 0.0;  // strike equivalente: na média iniciada, o que falta para a parte que não fixou
    double atm = 0.0, scale = 1.0;     // a do modelo e a razão do smile
};
inline std::optional<StrikeVol> strike_vol(const GenericMarket& m, const GenericFlow& f) {
    const auto at = smile_point(m, f);
    if (!at) return std::nullopt;
    StrikeVol o{at->strike, at->years, 0.0, smile_scale(m, f)};
    const auto& s = m.scalars[m.scalar(f.scalar)];
    if (at->key != s.name) {
        o.atm = commodity_corr(m, f.scalar).vol;
        return o;
    }
    double v = 0.0, a = 0.0;
    for (std::size_t b = 0; b < s.vol_steps() && a < at->years; ++b) {
        const double e = b < s.vol_shape.edges.size() ? std::min(s.vol_shape.edges[b], at->years) : at->years;
        v += s.sigma(b) * s.sigma(b) * (e - a), a = e;
    }
    o.atm = std::sqrt(v / at->years);
    return o;
}

}  // namespace qf::xa::gmc
