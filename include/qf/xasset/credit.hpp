#pragma once
// =============================================================================
//  Curvas de crédito: spread -> hazard rate -> sobrevivência e default
// =============================================================================
//
// O objeto central é a INTENSIDADE de default (hazard rate) lambda(t):
//
//   P[default em (t, t+dt] | vivo em t] = lambda(t) dt
//
//   sobrevivência     Q(t)      = exp(-Lambda(t)),   Lambda(t) = int_0^t lambda(u) du
//   default até t     PD(t)     = 1 - Q(t)
//   default em (a,b]  PD(a,b)   = Q(a) - Q(b)        (incondicional, visto de hoje)
//   condicional       PD(a,b|a) = 1 - Q(b)/Q(a)
//
// Aqui lambda é constante por faixa (piecewise constant): lambda_i vale em
// [times[i-1], times[i]), e a última faixa se estende para sempre. Então
// Lambda é linear por partes e Q é exponencial por partes.
//
// ---- de onde vem lambda --------------------------------------------------
//
// Ninguém observa lambda: observa SPREADS e infere lambda. Duas formas:
//
// (1) Spread zero (spread de título/debênture sobre o livre de risco):
//       preço arriscado de 1 em T = P(0,T) * exp(-s(T) T)
//     Com recuperação R sobre o valor de face (aprox.) vale o "triângulo de crédito"
//       s ~ lambda * (1 - R)        =>   Lambda(T) = s(T) T / LGD
//     e lambda de cada faixa sai da diferença de Lambda entre vértices.
//
// (2) CDS: o spread par s(T) iguala as duas pernas do CDS de prazo T:
//       prêmio:   s * sum_j Delta_j P(t_j) [Q(t_j) + (Q(t_{j-1}) - Q(t_j))/2]   (acrual no default)
//       proteção: LGD * int_0^T P(u) dPD(u)  ~  LGD * sum P(u_mid) (Q(u_{k-1}) - Q(u_k))
//     O bootstrap acha lambda_1 para o 1º prazo, depois lambda_2 com lambda_1
//     fixo, etc. (cada prazo novo só depende da faixa nova).
//
// O triângulo é a aproximação de CDS com prêmio pago continuamente e
// lambda e juros constantes; o bootstrap é o exato (para este modelo).

#include <cmath>
#include <fstream>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace qf::xa {

class CreditCurve {
public:
    CreditCurve() = default;
    CreditCurve(std::string name, std::vector<double> times, std::vector<double> hazards, double recovery)
        : name_(std::move(name)), times_(std::move(times)), hazards_(std::move(hazards)), recovery_(recovery) {
        validate();
    }

    static CreditCurve flat(std::string name, double hazard, double recovery) {
        return CreditCurve(std::move(name), {1.0}, {hazard}, recovery);
    }

    const std::string& name() const { return name_; }
    const std::vector<double>& times() const { return times_; }
    const std::vector<double>& hazards() const { return hazards_; }
    double recovery() const { return recovery_; }
    double lgd() const { return 1.0 - recovery_; }

    double hazard(double t) const {
        for (std::size_t i = 0; i < times_.size(); ++i)
            if (t < times_[i]) return hazards_[i];
        return hazards_.back();
    }

    // Lambda(t) = int_0^t lambda
    double cum_hazard(double t) const {
        if (t <= 0.0) return 0.0;
        double L = 0.0, a = 0.0;
        for (std::size_t i = 0; i < times_.size(); ++i) {
            const double b = i + 1 < times_.size() ? times_[i] : INFINITY;  // última faixa: até o infinito
            if (t <= b) return L + hazards_[i] * (t - a);
            L += hazards_[i] * (b - a);
            a = b;
        }
        return L;
    }

    double survival(double t) const { return std::exp(-cum_hazard(t)); }
    double default_prob(double t) const { return 1.0 - survival(t); }
    double default_prob(double t1, double t2) const { return survival(t1) - survival(t2); }

    // Spread zero implícito (triângulo): s(T) = LGD * Lambda(T) / T
    double zero_spread(double T) const { return lgd() * cum_hazard(T) / T; }

    void validate() const {
        if (times_.empty() || times_.size() != hazards_.size())
            throw std::invalid_argument("CreditCurve " + name_ + ": times e hazards precisam ter o mesmo tamanho");
        for (std::size_t i = 0; i < times_.size(); ++i) {
            if (!(times_[i] > (i ? times_[i - 1] : 0.0)))
                throw std::invalid_argument("CreditCurve " + name_ + ": prazos precisam ser crescentes e > 0");
            if (!(hazards_[i] >= 0.0))
                throw std::invalid_argument("CreditCurve " + name_ +
                                            ": hazard negativo (spreads caem rapido demais com o prazo: "
                                            "a probabilidade acumulada de default diminuiria)");
        }
        if (!(recovery_ >= 0.0 && recovery_ < 1.0))
            throw std::invalid_argument("CreditCurve " + name_ + ": recuperacao precisa estar em [0, 1)");
    }

private:
    std::string name_;
    std::vector<double> times_;    // fim de cada faixa
    std::vector<double> hazards_;  // lambda de cada faixa
    double recovery_ = 0.4;
};

// -----------------------------------------------------------------------------
//  (1) spreads zero -> hazard (triângulo de crédito por faixa)
// -----------------------------------------------------------------------------
inline CreditCurve credit_from_zero_spreads(const std::string& name, const std::vector<double>& tenors,
                                            const std::vector<double>& spreads, double recovery) {
    if (tenors.size() != spreads.size() || tenors.empty())
        throw std::invalid_argument("credit_from_zero_spreads: tenors e spreads de tamanhos diferentes");
    const double lgd = 1.0 - recovery;
    std::vector<double> h;
    double L_prev = 0.0, t_prev = 0.0;
    for (std::size_t i = 0; i < tenors.size(); ++i) {
        const double L = spreads[i] * tenors[i] / lgd;  // Lambda(T_i)
        h.push_back((L - L_prev) / (tenors[i] - t_prev));
        L_prev = L;
        t_prev = tenors[i];
    }
    return CreditCurve(name, tenors, h, recovery);
}

// -----------------------------------------------------------------------------
//  (2) CDS: pernas, spread par e bootstrap
// -----------------------------------------------------------------------------
using DiscountFn = std::function<double(double)>;

struct CdsLegs {
    double rpv01 = 0.0;       // valor de pagar 1 de prêmio por ano (com acrual no default)
    double protection = 0.0;  // valor da perna de proteção
};

// Pernas de um CDS de prazo T iniciado hoje, prêmio com `freq` pagamentos/ano.
// A proteção é integrada em `sub` passos por período de prêmio.
inline CdsLegs cds_legs(const CreditCurve& c, double T, const DiscountFn& df, int freq = 4, int sub = 8) {
    CdsLegs l;
    const int n = std::max(1, static_cast<int>(std::ceil(T * freq - 1e-9)));
    double t0 = 0.0;
    for (int j = 1; j <= n; ++j) {
        const double t1 = std::min(T, static_cast<double>(j) / freq);
        const double d = t1 - t0, q0 = c.survival(t0), q1 = c.survival(t1);
        l.rpv01 += d * df(t1) * (q1 + 0.5 * (q0 - q1));  // acrual no default: metade do período
        for (int k = 0; k < sub; ++k) {
            const double a = t0 + d * k / sub, b = t0 + d * (k + 1) / sub;
            l.protection += c.lgd() * df(0.5 * (a + b)) * (c.survival(a) - c.survival(b));
        }
        t0 = t1;
    }
    return l;
}

inline double cds_par_spread(const CreditCurve& c, double T, const DiscountFn& df, int freq = 4) {
    const CdsLegs l = cds_legs(c, T, df, freq);
    return l.protection / l.rpv01;
}

// Bootstrap: lambda de cada faixa por bisseção (o valor do CDS para quem compra
// proteção, protection - s * rpv01, cresce com lambda).
inline CreditCurve bootstrap_cds(const std::string& name, const std::vector<double>& tenors,
                                 const std::vector<double>& par_spreads, double recovery, const DiscountFn& df,
                                 int freq = 4) {
    if (tenors.size() != par_spreads.size() || tenors.empty())
        throw std::invalid_argument("bootstrap_cds: tenors e spreads de tamanhos diferentes");
    std::vector<double> t, h;
    for (std::size_t i = 0; i < tenors.size(); ++i) {
        t.push_back(tenors[i]);
        h.push_back(0.0);
        auto value = [&](double lam) {
            h.back() = lam;
            const CreditCurve c(name, t, h, recovery);
            const CdsLegs l = cds_legs(c, tenors[i], df, freq);
            return l.protection - par_spreads[i] * l.rpv01;
        };
        double lo = 0.0, hi = 10.0;
        if (value(lo) > 0.0)
            throw std::invalid_argument("bootstrap_cds " + name + ": spread do prazo " + std::to_string(tenors[i]) +
                                        " baixo demais, exigiria hazard negativo");
        for (int it = 0; it < 200 && hi - lo > 1e-14; ++it) {
            const double mid = 0.5 * (lo + hi);
            (value(mid) > 0.0 ? hi : lo) = mid;
        }
        h.back() = 0.5 * (lo + hi);
    }
    return CreditCurve(name, t, h, recovery);
}

// -----------------------------------------------------------------------------
//  Curva de spread por prazo (funding): constante por faixa, como o hazard
// -----------------------------------------------------------------------------
//
// Spread de funding s_f(t): quanto a tesouraria paga ACIMA do CDI para captar
// (borrow) ou recebe acima do CDI ao aplicar (lend), como taxa instantânea
// (por ano, contínua) em t.
class SpreadCurve {
public:
    SpreadCurve() : times_{1.0}, values_{0.0} {}
    SpreadCurve(std::string name, std::vector<double> times, std::vector<double> values)
        : name_(std::move(name)), times_(std::move(times)), values_(std::move(values)) {
        if (times_.empty() || times_.size() != values_.size())
            throw std::invalid_argument("SpreadCurve " + name_ + ": times e values de tamanhos diferentes");
    }
    static SpreadCurve flat(std::string name, double s) { return SpreadCurve(std::move(name), {1.0}, {s}); }

    // A partir de uma curva de crédito própria: s_f(t) = lambda_B(t) * LGD_B
    // (funding "justo": o credor só cobra a perda esperada do nosso default).
    static SpreadCurve from_credit(const CreditCurve& own) {
        std::vector<double> v;
        for (double h : own.hazards()) v.push_back(h * own.lgd());
        return SpreadCurve(own.name() + " (funding = lambda * LGD)", own.times(), v);
    }

    const std::string& name() const { return name_; }
    double at(double t) const {
        for (std::size_t i = 0; i < times_.size(); ++i)
            if (t < times_[i]) return values_[i];
        return values_.back();
    }

private:
    std::string name_;
    std::vector<double> times_, values_;
};

// -----------------------------------------------------------------------------
//  Leitura de spreads de arquivo
// -----------------------------------------------------------------------------
//
// CSV: name,kind,recovery,tenor,spread_bp
//   kind = ZERO (spread zero de título), CDS (spread par) ou FUNDING (curva de funding)
struct CreditQuote {
    std::string name, kind;
    double recovery = 0.4, tenor = 0.0, spread = 0.0;  // spread em decimal
};

struct CreditQuotes {
    std::vector<CreditQuote> rows;

    std::vector<CreditQuote> of(const std::string& name) const {
        std::vector<CreditQuote> r;
        for (const auto& q : rows)
            if (q.name == name) r.push_back(q);
        if (r.empty()) throw std::invalid_argument("CreditQuotes: sem cotacoes para " + name);
        return r;
    }

    // Curva de crédito (ZERO ou CDS). CDS precisa do desconto livre de risco.
    CreditCurve curve(const std::string& name, const DiscountFn& df = {}) const {
        const auto q = of(name);
        std::vector<double> t, s;
        for (const auto& x : q) t.push_back(x.tenor), s.push_back(x.spread);
        if (q[0].kind == "ZERO") return credit_from_zero_spreads(name, t, s, q[0].recovery);
        if (q[0].kind == "CDS") {
            if (!df) throw std::invalid_argument("CreditQuotes: CDS precisa da curva de desconto");
            return bootstrap_cds(name, t, s, q[0].recovery, df);
        }
        throw std::invalid_argument("CreditQuotes: " + name + " nao e curva de credito (kind " + q[0].kind + ")");
    }

    // Curva de funding: o spread zero de cada vértice vira taxa por faixa
    // (forward), do mesmo jeito que o hazard sai do spread zero.
    SpreadCurve funding(const std::string& name) const {
        const auto q = of(name);
        std::vector<double> t, v;
        double acc = 0.0, tp = 0.0;
        for (const auto& x : q) {
            if (x.kind != "FUNDING") throw std::invalid_argument("CreditQuotes: " + name + " nao e FUNDING");
            const double cum = x.spread * x.tenor;
            v.push_back((cum - acc) / (x.tenor - tp));
            t.push_back(x.tenor);
            acc = cum;
            tp = x.tenor;
        }
        return SpreadCurve(name, t, v);
    }
};

inline CreditQuotes load_credit_quotes(const std::string& path) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error("load_credit_quotes: nao abriu " + path);
    CreditQuotes out;
    std::string line;
    bool header = true;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (header) {
            header = false;
            continue;
        }
        std::stringstream ss(line);
        std::string a, b, c, d, e;
        std::getline(ss, a, ',');
        std::getline(ss, b, ',');
        std::getline(ss, c, ',');
        std::getline(ss, d, ',');
        std::getline(ss, e, ',');
        out.rows.push_back({a, b, std::stod(c), std::stod(d), std::stod(e) * 1e-4});
    }
    return out;
}

}  // namespace qf::xa
