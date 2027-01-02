#pragma once
// ENTRADAS DE MERCADO: curvas, ativos, vols, correlação, smile e o GenericMarket que junta tudo.

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "qf/xasset/linalg.hpp"
#include "qf/xasset/netting.hpp"

namespace qf::xa::gmc {

inline constexpr int kDaysPerYear = 252;
inline constexpr int kDaysPerBucket = 21;

enum class CurveDrift {
    Discrete,  // calculado da vol: martingal exato na grade
    Provided,  // o vetor mu[d] fornecido (por ano), sem nenhum ajuste
};

struct CurveRiskFactors {
    std::string name;
    std::vector<double> f0;                // forwards contínuas de hoje, por balde (M tenors)
    double h = 1.0 / 12.0;                 // largura do balde
    std::vector<std::vector<double>> vol;  // vol[k][d]: fator PCA k, tenor d (normal, anualizada)
    CurveDrift drift = CurveDrift::Discrete;
    std::vector<double> mu;                // só em Provided
    std::string quanto_spot;               // câmbio do ajuste quanto (vazio: deduzido do câmbio que a usa)
    // Curva derivada: forward = base + spread, sem fator estocástico próprio
    std::string base_curve;
    std::vector<double> spread;
    // HAZARD DE UMA REFERÊNCIA DE CDS (cds.hpp): f0 são as hazards a termo, e esta é a curva de juros da moeda do CDS. O drift
    // passa a ser o da curva com risco (juros + hazard) menos o dos juros: assim todo pagamento condicionado à sobrevivência
    // continua martingal, com hazard e juros correlacionados
    std::string credit_of;
    // PROJEÇÃO COM VOL PRÓPRIA (SOFR): f0 é a forward projetada inteira, e esta é a curva que desconta os fluxos dela (o cupom
    // cambial). O drift passa a ser o que deixa cada forward parada em média na medida do desconto. Ver taxas_flutuantes.md
    std::string discounted_by;

    bool derived() const { return !base_curve.empty(); }
    std::size_t tenors() const { return derived() ? spread.size() : f0.size(); }
    std::string factor_name(std::size_t k) const { return name + "#" + std::to_string(k); }
};

inline CurveRiskFactors derived_curve(std::string name, std::string base, std::vector<double> spread) {
    CurveRiskFactors c;
    c.name = std::move(name);
    c.base_curve = std::move(base);
    c.spread = std::move(spread);
    return c;
}

struct ScalarDrift {
    bool rate_differential = false;
    std::string dom, foreign;
    double mu = 0.0;
};
inline ScalarDrift RateDifferential(std::string dom, std::string foreign) {
    return {true, std::move(dom), std::move(foreign), 0.0};
}
inline ScalarDrift Deterministic(double mu) { return {false, "", "", mu}; }

// Hazard, funding e vol de ativo: constantes por faixa [edges[b-1], edges[b]), a última é aberta.
struct StepCurve {
    std::vector<double> edges, values;  // values.size() == edges.size() + 1
    std::size_t bucket(double t) const {
        return static_cast<std::size_t>(std::upper_bound(edges.begin(), edges.end(), t + 1e-12) - edges.begin());
    }
    double at(double t) const { return values[bucket(t)]; }
    double integral(double t) const {
        double I = 0.0, a = 0.0;
        for (std::size_t b = 0; b < values.size() && a < t; ++b) {
            const double e = b < edges.size() ? std::min(edges[b], t) : t;
            I += values[b] * (e - a);
            a = e;
        }
        return I;
    }
};

inline StepCurve flat_curve(double v) { return {{}, {v}}; }

// VOL POR PRAZO. A vol do ativo em t é  sigma(t) = vol * vol_shape(t).  Vazio: constante. As faixas mudam em meses
// inteiros da grade. `vol` é o nível: um choque nele (vega de ativo, --vol-pct) move todas as faixas na proporção.
struct ScalarRiskFactors {
    std::string name;
    double S0 = 1.0;
    double vol = 0.2;
    ScalarDrift drift;
    StepCurve vol_shape{{}, {}};
    std::string jumps_with;   // câmbio cujo salto no default ele acompanha: preço em dólar convertido em reais (commodity.hpp)
    bool zero_drift = false;  // só na SIMULAÇÃO: E[S(t)] = S0. O forward do MtM continua saindo das curvas (PFE)

    std::size_t vol_steps() const { return std::max<std::size_t>(vol_shape.values.size(), 1); }
    double sigma(std::size_t b) const { return vol_shape.values.empty() ? vol : vol * vol_shape.values[b]; }
};
// sigma por faixa -> nível (média quadrática até a última mudança de faixa) e formato
inline void set_vol_term(ScalarRiskFactors& x, std::vector<double> edges, const std::vector<double>& sigma) {
    if (sigma.size() != edges.size() + 1) throw std::invalid_argument("Ativo " + x.name + ": uma vol a mais que mudancas de faixa");
    double v = 0.0, a = 0.0;
    for (std::size_t b = 0; b < edges.size(); ++b) v += sigma[b] * sigma[b] * (edges[b] - a), a = edges[b];
    x.vol = edges.empty() ? sigma[0] : std::sqrt(v / a);
    x.vol_shape = {{}, {}};
    if (edges.empty()) return;
    if (!(x.vol > 0.0)) throw std::invalid_argument("Ativo " + x.name + ": vol por prazo pede vol positiva");
    for (double y : sigma) x.vol_shape.values.push_back(y / x.vol);
    x.vol_shape.edges = std::move(edges);
}

// Correlação de TODOS os fatores brownianos, por nome ("DI#0", ..., "USDBRL").
class CorrelationData {
public:
    CorrelationData() = default;
    CorrelationData(const std::vector<std::string>& names, std::vector<double> matrix)
        : n_(names.size()), c_(std::move(matrix)) {
        if (c_.size() != n_ * n_) throw std::invalid_argument("CorrelationData: matriz com tamanho errado");
        for (std::size_t i = 0; i < n_; ++i) {
            if (!index_.emplace(names[i], i).second)
                throw std::invalid_argument("CorrelationData: fator repetido " + names[i]);
            if (c_[i * n_ + i] != 1.0) throw std::invalid_argument("CorrelationData: diagonal deve ser 1");
            for (std::size_t j = 0; j < i; ++j)
                if (c_[i * n_ + j] != c_[j * n_ + i]) throw std::invalid_argument("CorrelationData: nao simetrica");
        }
    }
    void set(const std::string& a, const std::string& b, double r) { c_[at(a) * n_ + at(b)] = c_[at(b) * n_ + at(a)] = r; }
    std::size_t size() const { return n_; }
    const std::map<std::string, std::size_t>& index() const { return index_; }
    std::size_t at(const std::string& name) const {
        const auto it = index_.find(name);
        if (it == index_.end()) throw std::invalid_argument("CorrelationData: fator sem correlacao: " + name);
        return it->second;
    }
    double rho(const std::string& a, const std::string& b) const { return c_[at(a) * n_ + at(b)]; }

    // Submatriz (row-major) dos fatores pedidos, na ordem pedida.
    std::vector<double> submatrix(const std::vector<std::string>& names) const {
        std::vector<std::size_t> ix;
        for (const auto& s : names) ix.push_back(at(s));
        std::vector<double> m(ix.size() * ix.size());
        for (std::size_t i = 0; i < ix.size(); ++i)
            for (std::size_t j = 0; j < ix.size(); ++j) m[i * ix.size() + j] = c_[ix[i] * n_ + ix[j]];
        return m;
    }
    std::vector<double> cholesky(const std::vector<std::string>& names) const {
        return qf::xa::cholesky(submatrix(names), names.size());
    }

private:
    std::size_t n_ = 0;
    std::vector<double> c_;
    std::map<std::string, std::size_t> index_;
};

// De onde saiu a taxa de uma moeda sem curva própria (currency.hpp)
struct CurrencySource {
    std::string kind;         // "termo_brl", "termo_usd" ou "premissa"
    double last_quote = 0.0;  // anos: depois disto a taxa é extrapolada
};
// Commodity em dólar, simulada em reais (commodity.hpp)
struct CommodityInfo {
    std::string name, unit;
    double spot_usd = 0.0, vol_usd = 0.0;
    double last_quote = 0.0;  // anos: depois disto a curva futura é extrapolada
};
// Forma do smile: vol(K, T) / vol no dinheiro(T). Montagem e convenções em smile.hpp. O strike fica parado
struct SmileSurface {
    struct Slice {
        double T = 0.0, F = 0.0, atm = 0.0;  // prazo, forward e vol no dinheiro do dia em que foi montada
        std::vector<double> x, r;            // x = ln(K/F) / (atm sqrt(T)), crescente; r = a razão
    };
    double spot = 0.0;
    std::vector<Slice> slices;  // por prazo

    // Cúbica monótona por partes (Fritsch-Carlson); constante fora dos pontos
    static double interpolate(const std::vector<double>& x, const std::vector<double>& y, double at) {
        if (at <= x.front()) return y.front();
        if (at >= x.back()) return y.back();
        const std::size_t n = x.size(), j = static_cast<std::size_t>(std::upper_bound(x.begin(), x.end(), at) - x.begin()) - 1;
        auto slope = [&](std::size_t k) { return (y[k + 1] - y[k]) / (x[k + 1] - x[k]); };
        auto tangent = [&](std::size_t k) {
            if (k == 0 || k == n - 1) return slope(k ? n - 2 : 0);
            const double a = slope(k - 1), b = slope(k), ha = x[k] - x[k - 1], hb = x[k + 1] - x[k];
            return a * b <= 0.0 ? 0.0 : 3.0 * (ha + hb) / ((2.0 * hb + ha) / a + (hb + 2.0 * ha) / b);
        };
        const double h = x[j + 1] - x[j], u = (at - x[j]) / h, v = 1.0 - u;
        return v * v * (1.0 + 2.0 * u) * y[j] + u * u * (3.0 - 2.0 * u) * y[j + 1] + h * u * v * (v * tangent(j) - u * tangent(j + 1));
    }
    double forward(double T) const {  // ln F linear entre os prazos; depois do último, com a mesma inclinação
        double t0 = 0.0, a = std::log(spot);
        for (std::size_t k = 0; k < slices.size(); ++k) {
            const double t1 = slices[k].T, b = std::log(slices[k].F);
            if (T <= t1 || k + 1 == slices.size()) return std::exp(a + (b - a) * (T - t0) / (t1 - t0));
            t0 = t1, a = b;
        }
        return spot;
    }
    double atm(double T) const {  // variância linear entre os prazos; vol constante fora
        if (T <= slices.front().T) return slices.front().atm;
        for (std::size_t k = 1; k < slices.size(); ++k)
            if (T <= slices[k].T) {
                const auto &a = slices[k - 1], &b = slices[k];
                const double u = (T - a.T) / (b.T - a.T);
                return std::sqrt(((1.0 - u) * a.atm * a.atm * a.T + u * b.atm * b.atm * b.T) / T);
            }
        return slices.back().atm;
    }
    double ratio(double K, double T) const {
        const double x = std::log(K / forward(T)) / (atm(T) * std::sqrt(T));
        if (T <= slices.front().T) return interpolate(slices.front().x, slices.front().r, x);
        for (std::size_t k = 1; k < slices.size(); ++k)
            if (T <= slices[k].T) {
                const auto &a = slices[k - 1], &b = slices[k];
                const double u = (T - a.T) / (b.T - a.T);
                return (1.0 - u) * interpolate(a.x, a.r, x) + u * interpolate(b.x, b.r, x);
            }
        return interpolate(slices.back().x, slices.back().r, x);
    }
};
// Referência de CDS (cds.hpp). A hazard é a curva de mesmo nome
struct CreditInfo {
    std::string currency, pair;  // curva de juros da moeda; câmbio contra o numerário (vazio: a moeda é a do numerário)
    double recovery = 0.4, vol = 0.0;
    double last_quote = 0.0;     // anos: depois disto a hazard é a do último trecho
    std::vector<std::pair<double, double>> quotes = {};  // (anos, spread) de hoje
};
struct GenericMarket {
    std::string numeraire;  // curva da conta corrente
    std::vector<CurveRiskFactors> curves;
    std::vector<ScalarRiskFactors> scalars;
    CorrelationData corr;
    std::string vol_source;  // de onde vêm as vols: "historica", "implicita", "sintetica" ou vazio (não informado)
    std::string vol_kept;    // com vol_source = "implicita": fatores sem cotação de opção, que ficaram com a histórica
    std::map<std::string, CurrencySource> currency_source;  // por par; quem tem curva própria não aparece
    std::map<std::string, CommodityInfo> commodities;       // por par ("BRENTBRL"). Não são câmbio, embora usem o mesmo drift
    std::map<std::string, CreditInfo> credits;              // referências de CDS, pelo nome da curva de hazard
    std::map<std::string, SmileSurface> smiles;             // por ativo; a commodity em US$, pelo código. Ver smile.hpp
    // SIMULAR COM UMA VOL, APREÇAR COM OUTRA (PFE). As vols e correlações acima movem os cenários. Com `pricing`, o valor
    // futuro de opções e as convexidades usam as dele. Mesmas curvas e ativos, na mesma ordem. Só para SensMode::None.
    std::shared_ptr<const GenericMarket> pricing;

    std::size_t curve(const std::string& n) const {
        for (std::size_t i = 0; i < curves.size(); ++i)
            if (curves[i].name == n) return i;
        throw std::invalid_argument("GenericMarket: curva inexistente: " + n);
    }
    std::size_t scalar(const std::string& n) const {
        for (std::size_t i = 0; i < scalars.size(); ++i)
            if (scalars[i].name == n) return i;
        throw std::invalid_argument("GenericMarket: ativo inexistente: " + n);
    }
    std::size_t base_of(std::size_t c) const { return curves[c].derived() ? curve(curves[c].base_curve) : c; }
    // Curva cujos fatores entram no drift de c, além dos próprios: os juros de uma hazard, ou o desconto de uma projeção
    std::size_t drift_partner(std::size_t c) const {
        const auto& q = curves[c];
        return !q.credit_of.empty() ? base_of(curve(q.credit_of)) : !q.discounted_by.empty() ? base_of(curve(q.discounted_by)) : c;
    }
};

// A derivada `name` vira projeção com vol própria: a mesma forward de hoje, com a vol dada. A correlação é por conta de quem chama
inline void give_own_vol(GenericMarket& m, const std::string& name, std::vector<std::vector<double>> vol) {
    const std::size_t c = m.curve(name);
    if (!m.curves[c].derived()) throw std::invalid_argument("Curva " + name + ": ja tem vol propria");
    const CurveRiskFactors &old = m.curves[c], &base = m.curves[m.base_of(c)];
    CurveRiskFactors q;
    q.name = name, q.h = base.h, q.discounted_by = old.base_curve, q.vol = std::move(vol);
    for (std::size_t j = 0; j < std::min(old.spread.size(), base.f0.size()); ++j) q.f0.push_back(base.f0[j] + old.spread[j]);
    m.curves[c] = std::move(q);
}

}  // namespace qf::xa::gmc
