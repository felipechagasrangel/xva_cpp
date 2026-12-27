#pragma once
// =============================================================================
//  CDS de um nome: curva de hazard da referência, contrato e spread justo (docs/conceitos/cds.md)
// =============================================================================
//  O CDS troca um prêmio (spread x notional, por trimestre) pela proteção: (1 - recuperação) x notional se a referência quebrar.
//  A hazard da referência entra no mercado como MAIS UMA CURVA do HJM: forwards por balde, vol por prazo e correlação com os
//  outros fatores. Com S(t,T) = exp(-integral das hazards a termo) e P o desconto na moeda do CDS, em cada cenário:
//      prêmio     c x soma alfa_j P(T_j) S(T_j)
//      proteção   soma [ (1 - rec) - c x acruado ] P(e) [ S(s) - S(e) ]        por mês (s, e]
//  Quem quebra no mês (s, e] é pago em e: perto da prática, em que o leilão da recuperação leva algumas semanas.
//  Simplificação: P(e) S(s) sem a convexidade de um mês entre hazard e juros.

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "qf/xasset/data.hpp"
#include "qf/xasset/generic_mc.hpp"

namespace qf::xa::gmc {

inline constexpr double kCdsBasis = 365.0 / 360.0;  // ACT/360 por ano de 252 dias úteis

struct CdsPeriod {
    double start = 0.0, end = 0.0, accrued = 0.0;  // acruado médio de quem quebra dentro dele
    double premium = 0.0;                          // alfa pago no fim, se é data de prêmio
};
// Meses e trimestres contados do vencimento para trás. O primeiro trimestre pode ser curto
inline std::vector<CdsPeriod> cds_periods(int maturity_days) {
    if (maturity_days < 1) throw std::invalid_argument("CDS: vencido");
    std::vector<CdsPeriod> v;
    for (int e = maturity_days; e > 0; e -= kDaysPerBucket) {
        const int s = std::max(e - kDaysPerBucket, 0), q = (maturity_days - e) % 63;  // dias de e até o próximo prêmio
        const int paid = std::max(e + q - 63, 0);                                     // último prêmio pago antes de e
        const double yr = kDaysPerYear;
        v.push_back({s / yr, e / yr, kCdsBasis * (0.5 * (s + e) - paid) / yr, q == 0 ? kCdsBasis * (e - paid) / yr : 0.0});
    }
    std::reverse(v.begin(), v.end());
    return v;
}

// Valor hoje, por unidade de notional: proteção (sem o prêmio) e quanto custa 1 de spread. Justo = protection / annuity
struct CdsLegs {
    double protection = 0.0, annuity = 0.0;
    double par() const { return protection / annuity; }
};
inline double curve_integral(const std::vector<double>& f, double T) {
    double s = 0.0;
    for (std::size_t j = 0; j / 12.0 < T - 1e-12; ++j) s += f[std::min(j, f.size() - 1)] * (std::min(T, (j + 1) / 12.0) - j / 12.0);
    return s;
}
inline CdsLegs cds_legs(const std::vector<double>& rates, const std::vector<double>& hazard, double recovery, int maturity_days) {
    CdsLegs o;
    for (const auto& p : cds_periods(maturity_days)) {
        const double P = std::exp(-curve_integral(rates, p.end)), Se = std::exp(-curve_integral(hazard, p.end)), dies = std::exp(-curve_integral(hazard, p.start)) - Se;
        o.protection += (1.0 - recovery) * P * dies;
        o.annuity += p.accrued * P * dies + p.premium * P * Se;
    }
    return o;
}

struct CdsQuote {
    double years = 0.0, spread = 0.0;
};
// Hazards mensais que devolvem os spreads cotados: constantes entre um prazo e o seguinte
inline std::vector<double> bootstrap_hazard(const std::vector<double>& rates, const std::vector<CdsQuote>& quotes, double recovery, std::size_t months) {
    if (quotes.empty() || !(recovery >= 0.0 && recovery < 1.0)) throw std::invalid_argument("CDS: pede spreads e recuperacao entre 0 e 1");
    std::vector<double> h(months, 0.0);
    std::size_t from = 0;
    for (std::size_t q = 0; q < quotes.size(); ++q) {
        const std::size_t to = static_cast<std::size_t>(std::lround(12.0 * quotes[q].years));
        if (to <= from || !(quotes[q].spread > 0.0)) throw std::invalid_argument("CDS: prazos em ordem, em meses inteiros, e spreads positivos");
        auto gap = [&](double x) {
            std::vector<double> t(h.begin(), h.begin() + static_cast<std::ptrdiff_t>(std::min(from, months)));
            t.resize(to, x);
            const auto l = cds_legs(rates, t, recovery, static_cast<int>(to) * kDaysPerBucket);
            return l.protection - quotes[q].spread * l.annuity;
        };
        double lo = 0.0, hi = 5.0;
        if (gap(lo) > 0.0 || gap(hi) < 0.0) throw std::invalid_argument("CDS: o spread de " + std::to_string(quotes[q].years) + " anos pede hazard negativa ou acima de 500%");
        for (int k = 0; k < 80; ++k) (gap(0.5 * (lo + hi)) < 0.0 ? lo : hi) = 0.5 * (lo + hi);
        for (std::size_t j = from; j < months && (j < to || q + 1 == quotes.size()); ++j) h[j] = 0.5 * (lo + hi);
        from = to;
        if (from >= months) break;
    }
    return h;
}

struct CreditName {
    std::string name, currency;             // curva de juros da moeda do CDS
    double recovery = 0.4;
    std::vector<CdsQuote> quotes;
    double vol = 0.5, reversion = 0.2;      // vol relativa do spread curto, e a queda dela com o prazo: vol e^{-reversion x prazo}
    std::map<std::string, double> corr;     // com fatores do mercado ("USDBRL", "DI#0"). Os outros saem destes, por regressão
};
// Junta a referência ao mercado. A vol é normal (absoluta): vol relativa x hazard a termo de hoje
inline GenericMarket add_reference(GenericMarket m, const CreditName& c) {
    auto bad = [&](const std::string& s) { return std::invalid_argument("referencia " + c.name + ": " + s); };
    for (const auto& x : m.curves)
        if (x.name == c.name) throw bad("ja existe uma curva com este nome");
    if (!(c.vol >= 0.0 && c.reversion >= 0.0)) throw bad("vol e reversao >= 0");
    const auto &own = m.curves[m.curve(c.currency)], &base = m.curves[m.base_of(m.curve(c.currency))];
    std::vector<double> rates = base.f0;
    for (std::size_t j = 0; own.derived() && j < rates.size(); ++j) rates[j] += own.spread[j];
    CreditInfo info{c.currency, "", c.recovery, c.vol, c.quotes.empty() ? 0.0 : c.quotes.back().years};
    if (c.currency != m.numeraire) {
        for (const auto& x : m.scalars)
            if (x.drift.rate_differential && x.drift.foreign == c.currency && x.drift.dom == m.numeraire && !m.commodities.count(x.name)) info.pair = x.name;
        if (info.pair.empty()) throw bad("a moeda " + c.currency + " nao tem cambio contra " + m.numeraire);
    }
    CurveRiskFactors k;
    k.name = c.name, k.credit_of = c.currency;
    for (const auto& q : c.quotes) info.quotes.push_back({q.years, q.spread});
    k.f0 = bootstrap_hazard(rates, c.quotes, c.recovery, rates.size());
    k.vol.emplace_back();
    for (std::size_t j = 0; j < k.f0.size(); ++j) k.vol[0].push_back(c.vol * k.f0[j] * std::exp(-c.reversion * j / 12.0));

    std::vector<std::string> names(m.corr.size());
    for (const auto& [n, i] : m.corr.index()) names[i] = n;
    std::vector<std::string> given;
    std::vector<double> r;
    for (const auto& [who, x] : c.corr) {
        if (!m.corr.index().count(who) || !(std::fabs(x) < 1.0)) throw bad("correlacao invalida com " + who);
        given.push_back(who), r.push_back(x);
    }
    // pesos da regressão nos fatores informados: R w = r, por Cholesky
    const std::size_t g = given.size(), n0 = names.size(), n = n0 + 1;
    std::vector<double> w = r;
    if (g) {
        const auto L = m.corr.cholesky(given);
        for (std::size_t i = 0; i < g; ++i) {
            for (std::size_t j = 0; j < i; ++j) w[i] -= L[i * g + j] * w[j];
            w[i] /= L[i * g + i];
        }
        for (std::size_t i = g; i-- > 0;) {
            for (std::size_t j = i + 1; j < g; ++j) w[i] -= L[j * g + i] * w[j];
            w[i] /= L[i * g + i];
        }
    }
    std::vector<double> R(n * n, 1.0);
    for (std::size_t i = 0; i < n0; ++i) {
        for (std::size_t j = 0; j < i; ++j) R[i * n + j] = R[j * n + i] = m.corr.rho(names[i], names[j]);
        double x = 0.0;
        for (std::size_t a = 0; a < g; ++a) x += w[a] * (names[i] == given[a] ? 1.0 : m.corr.rho(names[i], given[a]));
        R[i * n + n0] = R[n0 * n + i] = x;
    }
    names.push_back(k.factor_name(0));
    try {
        (void)qf::xa::cholesky(R, n);
    } catch (const std::domain_error&) {
        throw bad("as correlacoes pedidas nao combinam com as que ja existem no mercado");
    }
    m.curves.push_back(std::move(k));
    m.corr = CorrelationData(std::move(names), std::move(R));
    m.credits.emplace(c.name, std::move(info));
    return m;
}

// Arquivo: referencia,item,chave,valor (exemplo inventado: data/cds_ilustrativo.csv)
//   currency,DI|USD,  recovery,,0.4  spread,ANOS,0.02  vol,,0.5  vol_hist,,0.6 (só o PFE)  reversion,,0.2  corr,FATOR,0.5
struct FileReference {
    CreditName name;
    double vol_hist = 0.0;
};
inline std::vector<FileReference> read_references(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("CDS: nao abri " + path);
    std::vector<FileReference> rows;
    std::string line;
    bool header = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (!header) { header = true; continue; }
        const auto f = split_csv(line);
        try {
            if (f.size() != 4 || f[0].empty()) throw std::invalid_argument("colunas");
            auto it = std::find_if(rows.begin(), rows.end(), [&](const auto& r) { return r.name.name == f[0]; });
            if (it == rows.end()) rows.push_back({}), it = rows.end() - 1, it->name.name = f[0];
            CreditName& c = it->name;
            if (f[1] == "currency") { c.currency = f[2]; continue; }
            const double v = std::stod(f[3]);
            if (!std::isfinite(v)) throw std::invalid_argument("numero");
            if (f[1] == "recovery") c.recovery = v;
            else if (f[1] == "spread") c.quotes.push_back({std::stod(f[2]), v});
            else if (f[1] == "vol") c.vol = v;
            else if (f[1] == "vol_hist") it->vol_hist = v;
            else if (f[1] == "reversion") c.reversion = v;
            else if (f[1] == "corr") c.corr[f[2]] = v;
            else throw std::invalid_argument("item");
        } catch (const std::exception&) {
            throw std::invalid_argument("CDS: linha invalida: " + line);
        }
    }
    if (rows.empty()) throw std::invalid_argument("CDS: arquivo vazio: " + path);
    return rows;
}
inline GenericMarket add_references(GenericMarket m, const std::string& path, bool historical = false) {
    for (auto& [c, hist] : read_references(path)) {
        if (historical && hist != 0.0) c.vol = hist;
        m = add_reference(std::move(m), c);
    }
    return m;
}

inline CdsLegs cds_legs(const GenericMarket& m, const std::string& ref, int maturity_days) {
    const auto &h = m.curves[m.curve(ref)], &own = m.curves[m.curve(h.credit_of)];
    std::vector<double> rates = m.curves[m.base_of(m.curve(h.credit_of))].f0;
    for (std::size_t j = 0; own.derived() && j < rates.size(); ++j) rates[j] += own.spread[j];
    return cds_legs(rates, h.f0, m.credits.at(ref).recovery, maturity_days);
}

// notional na moeda do CDS; > 0: compramos proteção. joint: parte dos defaults do cliente que derruba também a referência
inline GenericTrade cds_on(std::string id, const GenericMarket& m, const std::string& ref, double notional, double spread, int maturity_days, double joint = 0.0) {
    const auto it = m.credits.find(ref);
    if (it == m.credits.end()) throw std::invalid_argument(id + ": referencia de CDS desconhecida: " + ref);
    const CreditInfo& c = it->second;
    GenericTrade t;
    t.id = std::move(id);
    t.reference = CreditReference{ref, joint, notional * (1.0 - c.recovery), c.pair};
    auto pay = [&](double T, double amount, double alive) {
        GenericFlow f;
        f.curve = c.currency, f.t_pay = T, f.amount = amount, f.scalar = c.pair, f.credit = ref, f.t_alive = alive;
        t.flows.push_back(std::move(f));
    };
    for (const auto& p : cds_periods(maturity_days)) {
        const double loss = notional * (1.0 - c.recovery - spread * p.accrued);
        pay(p.end, loss, p.start);
        pay(p.end, -loss - notional * spread * p.premium, p.end);
    }
    return t;
}

}  // namespace qf::xa::gmc
