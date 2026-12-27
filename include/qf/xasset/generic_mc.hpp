#pragma once
// =============================================================================
//  Monte Carlo genérico dirigido por metadados + XVA + 3 modos de sensibilidade
//  (protótipo da arquitetura de docs/arquitetura/arquitetura_xva_aad_producao.md)
// =============================================================================
//
//  ENTRADA (metadados, por nome)         COMPILAÇÃO (1x)            CAMINHO (N x)
//  CurveRiskFactors, ScalarRiskFactors -> fatores ativos, Cholesky -> simula, precifica,
//  CorrelationData, GenericNettingSet     da submatriz, drifts,       colateral, acumula
//                                         trades com datas inteiras   (nada fica na RAM)
//
//  RELÓGIO. O tempo é contado em DIAS ÚTEIS inteiros (252/ano). Cada forward vale
//  num balde de h = 21 dias (1/12 de ano). A grade de simulação é um subconjunto dos
//  dias: os meses (Monthly, mais as datas t - MPOR dos CSAs) ou todos (Daily).
//
//  CURVA. f_c[j](t) = forward do balde j, indexada por VENCIMENTO (o mesmo modelo da
//  forma de Musiela, ver hjm_mf.hpp). No passo t -> t + dt, com i0 o balde de t:
//     f[j] += mu[d] dt + sqrt(dt) sum_k s[k][d] W_k,    d = j - i0 >= 1
//     mu_d  = (h/2) ( |S_d|^2 - |S_{d-1}|^2 ),   S_d = sum_{l=1}^{d} s[.][l]
//  (norma na correlação entre os fatores da curva). O martingal é exato nos vencimentos
//  mensais para QUALQUER dt <= 1 mês: h sum mu dt = Var/2 dos dois lados. Em vencimentos
//  no meio do balde (grade diária) sobra um resíduo ~ s^2 h^2/8 por ano (< 1e-6).
//  Curva estrangeira de um câmbio leva ainda o ajuste quanto: - sigma_X sum_k s[k][d] rho(k,X).
//
//  POR QUE O ADJOINT HÍBRIDO DISPENSA A FITA. drift e ruído não dependem de f0 nem de
//  S0, então df[j](t)/df0[j] = 1. Com G_c(m) = int_0^{t_m} f0_c:
//     d ln P_c(t_i,T_m) = dG_c(i) - dG_c(m)      d ln B(t_i) = dG_num(i)
//     d ln S(t_i) = d ln S0 + dG_dom(i) - dG_for(i)
//  TODO adjunto cai num vetor por (curva, data), acumulado entre os caminhos; f0 sai no
//  fim, uma vez, por dG(m)/df0[b] = dias do balde b antes de t_m. O gradiente de um fluxo
//  é o próprio valor do fluxo, então o adjunto de um trade custa como precificá-lo.
//
//  Com CSA, o peso de V(t) só é conhecido depois (o colateral de t + MPOR o usa, e o MTA
//  arrasta o saldo). Por isso são duas passadas por caminho: (1) valores e pesos, com
//  uma varredura reversa ESCALAR por grupo de colateral; (2) o mesmo caminho de novo
//  (mesmos Z), espalhando os pesos. A memória não depende do número de caminhos.
//
//  VEGA (GenericConfig::vega). A vol entra em cada passo, então os vetores G_c não bastam: o
//  choque do passo m só afeta os usos de f DEPOIS dele. A passada 2 anda de trás para a frente,
//  desfazendo os incrementos, com um adjunto bar_f[j] por balde. No passo m, com d = j - i0:
//     bar_s[k][d] += bar_f[j] W_k       bar_mu[d] += bar_f[j] dt      bar_sigma += bar_lnS (W - sigma dt)
//  bar_mu e o adjunto da convexidade K dos fluxos lognormais são lineares nos caminhos: ficam no
//  acumulador e são revertidos UMA vez, no fim (soma acumulada S_d, correlação e quanto).
//  Com o drift Provided, mu é dado e não entra na vega.
//
//  MEDIDAS. Com C_g o colateral do grupo g, E = V - sum C_g e D = 1/B (ponto da esquerda):
//     CVA   = LGD_C sum E[D max( E,0)] PD_C w_C        w_C = Q_B   (first-to-default)
//     DVA   = LGD_B sum E[D max(-E,0)] PD_B w_B        w_B = Q_C
//     FVA   = sum (E[D max(F,0)] s_b - E[D max(-F,0)] s_l) w_F dt  = FCA - FBA
//             F = V (FundingCollateral::None)  ou  V - sum C_fund (FromCsa), com
//             C_fund = C_g com reuso, min(C_g,0) sem reuso
//             w_F = Q_C Q_B por netting set;  Q_B no líquido do portfólio
//     ColVA = sum (E[D max(C,0)] s_rec - E[D max(-C,0)] s_post) Q_C Q_B dt
//     total = CVA - DVA + FCA - FBA + ColVA     (a DEDUZIR de V(0))
//  Sinal do ColVA: + é custo. Pagamos s_rec sobre o que recebemos; ganhamos s_post sobre o que
//  entregamos (spreads sobre a taxa do numerário). survival_weighting = false: w = 1 em todos.
//  Padrões: crédito próprio com hazard 0 (Q_B = 1, DVA = 0), F = V e ColVA = 0.
//  Fora daqui: MVA (próximo passo opcional: exige a IM futura, por SIMM ou AMC) e KVA.
//
//  Opção: a variância é a do FORWARD (ativo + juros dos dois lados). Na europeia é exata no esquema; sobre a média, em US$ e
//  no quanto, entra pela tabela RateCov. Forward de ativo com drift
//  determinístico: S e^{mu (T-t)} (ignora a covariância com os juros).

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "aad/gradient.hpp"
#include "aad/number.hpp"
#include "qf/rng.hpp"
#include "qf/xasset/american_formula.hpp"
#include "qf/xasset/barrier_formula.hpp"
#include "qf/xasset/linalg.hpp"
#include "qf/xasset/lookback_formula.hpp"
#include "qf/xasset/netting.hpp"

namespace qf::xa::gmc {

inline constexpr int kDaysPerYear = 252;
inline constexpr int kDaysPerBucket = 21;

// =============================================================================
//  1. Entradas genéricas
// =============================================================================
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
};

// ---- trades: fluxos genéricos -------------------------------------------------
//  Fluxo pago em t_pay, descontado em `curve`:
//    sem ativo   amount
//    com ativo   amount * S(t_fix)                          (option = false)
//                amount * max( +-(S(t_fix) - strike), 0 )   (option = true)
//  Se t_fix <= 0, o fixing já aconteceu e `fixing` é obrigatório.
//
//  RESET (IPCA Reset, year-on-year): com t_reset, o fluxo é  amount * S(t_fix) / S(t_reset),
//  com t_reset <= t_fix <= t_pay. Se t_reset <= 0, informe `reset_fixing`. A esperança leva a
//  convexidade exata do modelo (ver LogFlow). Exige S com RateDifferential contra o numerário.
//  Nos fluxos SEM reset, t_fix < t_pay usa o forward puro, sem a convexidade do atraso; para
//  incluí-la, passe reset_fixing = 1.
//
//  ASIÁTICO (média aritmética): com `average`, S(t_fix) vira A = sum_j peso_j S(t_j), t_j <= t_pay. As datas da
//  média NÃO viram nós da grade. No modelo a taxa curta é constante dentro do mês, e isso dá, entre dois nós:
//    fixing futuro   ln do forward é linear em t: interpolação exata entre os forwards dos dois nós
//    fixing passado  E[S(t_j) | S nos nós vizinhos] = S_a^{1-u} S_b^u e^{sigma^2 (b-a) u (1-u) / 2} (ponte browniana)
//  O NDF fica exato. A opção trata a média que falta como lognormal com os dois primeiros momentos exatos (Levy),
//  e o que já fixou abate o strike. Ver docs/conceitos/asiaticas.md.
//  STRIKE FLUTUANTE (`floating_strike`, só opção): amount * max( +-(S(t_fix) - A), 0 ), com a média terminando até
//  t_fix. Opção de troca (Margrabe) entre dois lognormais com médias, variâncias e covariância exatas.
struct AverageFixing {
    double t = 0.0;               // dia da média (<= 0: já aconteceu, e `value` é obrigatório)
    double weight = 0.0;          // > 0
    std::optional<double> value;  // a PTAX daquele dia
    std::optional<double> per_value;  // só em RatioFx::Daily: `value` é o preço em US$, e este é a PTAX do mesmo dia
};
//  RAZÃO DE DOIS ATIVOS (`per`): o preço em dólar de uma commodity simulada em reais, c = S_scalar / S_per. Com
//  A = c(t_fix), ou a média de c, e X = S_per no último fixing:
//    Fixed    amount * f(A)       quanto: o câmbio do contrato já está em `amount`
//    Outside  amount * X * f(A)   strike em US$, convertido pela PTAX final
//    Inside   amount * f(A * X)   strike em R$, com a média convertida pela PTAX final
//    Daily    amount * max( +-sum_j peso_j (c_j - strike) X_j, 0 )   strike em US$, cada dia convertido pela sua PTAX
//             (só opção sobre a média). Opção de troca entre sum peso S_scalar e strike * sum peso S_per: Margrabe, com o
//             que já fixou somado ao lado positivo (Kirk). Sem a convexidade do atraso até t_pay, como o asiático
//  f(y) = y ou max( +-(y - strike), 0 ). Nenhum fator novo: E[e^{D_T} c] sai exato da álgebra de LogFlow, com o ajuste
//  quanto na convexidade. Opção europeia: Black. Sobre a média: Levy, com a covariância exata entre os fixings e X.
//  `per` precisa ser o ativo com que `scalar` salta (jumps_with): no default os dois saltam juntos, e c não se mexe.
enum class RatioFx { Fixed, Outside, Inside, Daily };
// Barreira observada de hoje até o fixing. `up`: está acima do câmbio. `in`: a opção só vale se tocar (knock-in); senão, só se
// não tocar (knock-out). `daily`: só o fixing de cada dia conta; senão, qualquer instante. `touched`: já tocou
struct Barrier {
    double level = 0.0;
    bool up = false, in = false, daily = false, touched = false;
};

// Lookback sobre o extremo de hoje até o fixing. Strike fixo: a call paga (máximo - K)+ e a put, (K - mínimo)+. Com
// GenericFlow::floating_strike, a call paga câmbio final - mínimo e a put, máximo - câmbio final.
// `daily`: só o fixing de cada dia conta. `extreme`: o que já foi observado; 0 se o período começa hoje
struct Lookback {
    bool daily = false;
    double extreme = 0.0;
};

struct GenericFlow {
    std::string curve;
    double t_pay = 0.0;
    double amount = 0.0;
    std::string scalar;
    std::optional<double> t_fix;  // sem valor: t_pay
    std::optional<double> fixing;
    bool option = false;
    double strike = 0.0;
    bool call = true;
    std::optional<double> t_reset;
    std::optional<double> reset_fixing;
    std::vector<AverageFixing> average;  // em ordem de data; vazio: sem média
    bool floating_strike = false;        // com `average` e `option`: o strike é a média, e `strike` fica 0
    std::string per;                     // com ele, `fixing` e `value` são o preço da razão (US$)
    RatioFx ratio_fx = RatioFx::Fixed;
    std::optional<double> per_fixing;    // X, se o último fixing já passou e o pagamento não
    std::optional<Barrier> barrier;      // só na opção europeia sobre um ativo
    std::optional<Lookback> lookback;    // idem
    bool american = false;               // idem: exercício em qualquer dia até o fixing. Depois de exercida, tire o trade da carteira
    std::string credit;                  // curva de hazard: só paga se a referência estiver viva em t_alive. Fluxo fixo; com `scalar`, em moeda estrangeira
    double t_alive = 0.0;
    bool cash = false;                   // já devido: vale amount (x câmbio) em qualquer data até t_pay
    double vol_scale = 1.0;              // opção: vol do strike / vol no dinheiro. O motor preenche, se o mercado tem smile
};

// Que ponto do smile esta opção usa: ativo, strike e prazo. Sem valor: não é opção, já fixou ou não depende do strike
struct SmilePoint {
    std::string key;
    double strike = 0.0, years = 0.0;
};
inline std::optional<SmilePoint> smile_point(const GenericMarket& m, const GenericFlow& f) {
    if (!f.option || f.floating_strike || f.scalar.empty()) return std::nullopt;
    const bool inside = !f.per.empty() && f.ratio_fx == RatioFx::Inside;
    const std::string& usd = m.scalars[m.scalar(f.scalar)].drift.foreign;
    SmilePoint p{f.per.empty() || inside ? f.scalar : usd, f.strike, f.average.empty() ? f.t_fix.value_or(f.t_pay) : f.average.back().t};
    if (p.years <= 0.0) return std::nullopt;
    double known = 0.0, left = 0.0;
    for (const auto& q : f.average) q.value ? known += q.weight * *q.value : left += q.weight;
    if (inside && known != 0.0) {  // o que fixou está em US$: em reais, pelo dólar a termo da própria superfície
        const auto C = m.smiles.find(f.scalar), c = m.smiles.find(usd);
        if (C != m.smiles.end() && c != m.smiles.end()) known *= C->second.forward(p.years) / c->second.forward(p.years);
    }
    if (left > 0.0) p.strike = (f.strike - known) / left;
    if (!(p.strike > 0.0)) return std::nullopt;  // o que fixou já decidiu o exercício
    return p;
}
inline double smile_scale(const GenericMarket& m, const GenericFlow& f) {
    const auto p = smile_point(m, f);
    const auto it = p ? m.smiles.find(p->key) : m.smiles.end();
    return it == m.smiles.end() ? 1.0 : it->second.ratio(p->strike, p->years);
}

// Perna CDI com principal. Em cada período [S,T], com saldo N e tau = T - S, paga em T
//     N ( A g - 1 + a ) + amortização,    A = e^{leverage * int_S^T r}
//     Compounded (padrão)  g = (1 + spread)^tau,  a = 0            "CDI + s% a.a." exponencial
//     Additive             g = 1,                 a = spread * tau
//  O percentual do CDI de contrato multiplica a taxa DIÁRIA: 1 + p((1+cdi)^{1/252} - 1). Aqui ele
//  é o expoente, que difere em ~ p(p-1)/2 r_dia^2 por dia (< 0,01 bp ao ano para p entre 0,8 e 1,2).
enum class CdiSpread { Compounded, Additive };
struct GenericCdiLeg {
    double notional = 0.0;          // com sinal: + recebemos. É o saldo no início da perna
    std::vector<double> pay_dates;  // as que já passaram (<= 0) só descontam a amortização
    double accrued = 1.0;           // A acumulado do período corrente até hoje (fixings; SEM o spread)
    double leverage = 1.0;
    double spread = 0.0;
    CdiSpread spread_kind = CdiSpread::Compounded;
    double start = 0.0;             // < 0: já iniciado (conta o tau do spread); > 0: início futuro
    std::vector<double> amort;      // por data de pagamento, > 0; vazio: tudo no fim
};

// Perna flutuante em taxa simples: SOFR diário ou Term SOFR, na moeda de `scalar`. Em cada período
// [S,E], com saldo N e alfa = basis * (E - S), paga em E, convertido pelo câmbio de E:
//     N ( R - 1 + spread * alfa ) + principal
//     tenor "1D"               R = prod_dias (1 + r_i d_i/360) = B_p(E)/B_p(S)        conhecido só em E
//     tenor "3M", "6M", ...    R = 1 + L alfa = P_p(u,S)/P_p(u,E),  u = S - fixing_lag dias úteis
//  p é a curva de projeção (`curve`); o desconto é a curva estrangeira f do câmbio. As duas precisam ter a
//  mesma base (p = f, ou uma derivada da outra): a diferença é determinística e E^{f,E}[R] = P_p(t,S)/P_p(t,E),
//  sem convexidade. Até o fixing as duas têm o MESMO valor. Depois, a taxa Term fica congelada, e a 1D
//  continua andando.
//  O período precisa ter o tamanho do tenor (senão haveria convexidade, que não é calculada). O primeiro
//  pode ser mais curto: a taxa sai da curva para o prazo quebrado.
//  Sem lookback nem atraso de pagamento.
//  CAP E FLOOR (`option`). Cada período paga em E, no lugar da taxa,   N max( +-(R - K'), 0 ),   sem spread nem principal:
//     K' = 1 + strike * alfa  (taxa simples)   ou   (1 + strike)^(E - S)  (compounded_strike: a convenção do CDI)
//  ln R é gaussiano com variância conhecida, então a fórmula de Black é EXATA no modelo, inclusive com desconto e câmbio
//  aleatórios. CDI: curve = curva do numerário, scalar vazio, tenor "1D". Ver docs/conceitos/cap_floor.md
enum class RateOption { None, Cap, Floor };
struct GenericFloatLeg {
    std::string curve;               // projeção
    std::string scalar;              // câmbio (vazio: moeda do numerário)
    double notional = 0.0;           // na moeda da perna; + recebemos. É o saldo no início
    std::string tenor = "1D";        // "1D" ou "nM" / "nY"
    std::vector<double> pay_dates;
    double start = 0.0;              // < 0: já iniciado
    double spread = 0.0;             // simples, na mesma contagem
    bool principal = true;           // paga a amortização e o saldo final
    int fixing_lag = 2;              // dias úteis entre o fixing e o início (só Term)
    double accrued = 1.0;            // 1D: fator acumulado do período corrente até hoje
    // Term: taxas já fixadas, na ordem de pay_dates. Fixing passado sem valor é erro, exceto num trade que
    // começa hoje ou depois: aí a taxa é a da curva de hoje.
    std::vector<std::optional<double>> fixings;
    std::vector<double> amort;       // como em GenericCdiLeg
    double basis = 365.0 / 360.0;    // ACT/360 por ano de 252 dias úteis
    std::vector<double> alpha;       // alfa exato de cada período; vazio: basis * (E - S)
    RateOption option = RateOption::None;
    double strike = 0.0;             // ao ano
    bool compounded_strike = false;
    double period_alpha(std::size_t j, double S, double E) const { return alpha.empty() ? basis * (E - S) : alpha[j]; }
};

// 0 para "1D"; senão, meses
inline int tenor_months(const std::string& s) {
    if (s == "1D") return 0;
    const bool digits = s.size() >= 2 && s.size() <= 3 && std::all_of(s.begin(), s.end() - 1, [](char c) { return c >= '0' && c <= '9'; });
    const int n = digits ? std::stoi(s.substr(0, s.size() - 1)) : 0;
    if (n < 1 || (s.back() != 'M' && s.back() != 'Y')) throw std::invalid_argument("tenor invalido: '" + s + "' (use 1D, 1M, 3M, 6M, 12M, ...)");
    return s.back() == 'Y' ? 12 * n : n;
}


// EXTINGUISHER: o trade acaba, sem mais pagamentos, quando a referência quebra. `recovery` é a fração do valor do
// trade paga na extinção. Ver docs/conceitos/extinguisher.md.
//   name vazio   a referência é a própria contraparte: usa a hazard do netting set
//   name         um terceiro, com a sua hazard. Trades com o mesmo nome acabam juntos
//   joint        parte dos defaults da contraparte que derrubam também a referência (choque comum). 0: independentes.
//                Limitada pela hazard da referência: ela não pode quebrar junto mais vezes do que quebra ao todo
// SALTO DO CÂMBIO NO DEFAULT (wrong-way risk). Quando alguém quebra, `scalar` salta para (1 + size) x o que valia.
// Antes disso ele deriva um pouco menos, para o forward de mercado não mudar: S_vivo(t) = S(t) exp(-size H(t)).
struct FxJump {
    std::string scalar;
    double size = 0.0;
    bool on() const { return size != 0.0; }
    bool operator==(const FxJump&) const = default;
};

struct Extinguisher {
    std::string name, rating;  // rating: o de onde set_engine tira a hazard de um terceiro
    double joint = 0.0, recovery = 0.0;
    StepCurve hazard{{}, {}};
    double lgd = 0.6;          // só para converter 1 bp de CDS em hazard
    FxJump fx_jump;            // no default do terceiro; o do cliente fica no netting set
    bool own() const { return name.empty(); }
};

// CDS: a hazard da referência é estocástica (uma curva do mercado, CurveRiskFactors::credit_of). O trade vale o que está nos
// fluxos enquanto ela vive, acaba quando ela quebra, e se ela quebrar JUNTO com o cliente passa a valer `payoff`.
//   joint   como em Extinguisher: parte dos defaults do cliente que derruba também a referência. É o wrong-way risk do CDS
//   payoff  a proteção, com sinal: +(1 - recuperação) x notional para quem comprou. Em `scalar`, se em moeda estrangeira
struct CreditReference {
    std::string curve;
    double joint = 0.0, payoff = 0.0;
    std::string scalar;
};

struct GenericTrade {
    std::string id;
    std::vector<GenericFlow> flows;
    std::vector<GenericCdiLeg> cdi;
    std::optional<Csa> csa;  // CSA próprio (sem valor: o do netting set, se houver)
    std::vector<GenericFloatLeg> floats;
    std::optional<Extinguisher> extinguisher;
    std::optional<CreditReference> reference;
};


struct GenericNettingSet {
    std::string id;
    std::vector<GenericTrade> trades;
    std::optional<Csa> csa;
    std::optional<double> balance;  // saldo de hoje no CSA do netting set (sem valor: o exigido em V(0))
    StepCurve hazard{{1, 3, 5, 10}, {0.02, 0.02, 0.02, 0.02, 0.02}};
    double lgd = 0.6;
    FxJump fx_jump;                 // no default da contraparte. Vale para todos os trades, com ou sem extinguisher
    std::vector<Extinguisher> references;  // terceiros que mexem no câmbio sem extinguir nada aqui: o "antes" de uma cotação
};

struct FundingCurves {
    StepCurve borrow{{1, 3, 5, 10}, {0.012, 0.012, 0.012, 0.012, 0.012}};
    StepCurve lend{{1, 3, 5, 10}, {0.004, 0.004, 0.004, 0.004, 0.004}};
};

struct OwnCredit {  // o nosso default. hazard 0: CVA unilateral e DVA = 0
    StepCurve hazard = flat_curve(0.0);
    double lgd = 0.6;
};

enum class GridKind { Monthly, Daily };
enum class SensMode { None, Hybrid, FullTape };
// Como tratar o salto do MTA nos deltas (de todo VA que depende do colateral), quando GenericConfig::mta_smooth = w > 0.
// d = exigido - saldo; a faixa é |d| entre MTA (1 - w/2) e MTA (1 + w/2).
//  Trigger   troca o gatilho por um smoothstep na própria simulação. Muda o preço, e o delta tem
//            variância enorme com w pequeno: d saldo/d saldo anterior chega a ~ -1.5/w na faixa,
//            e esses fatores se MULTIPLICAM de uma chamada para a outra.
//  Boundary  a simulação e os XVAs ficam exatos. O adjunto ganha o termo que a derivada pathwise
//            perde. A média é sobre o NÍVEL do MTA, um só por caminho: MTA (1 + s), com s na
//            faixa. Em cada nível crítico s* do caminho (onde alguma chamada deixa de ocorrer), soma
//              K_w(s*) * [XVA(MTA logo abaixo) - XVA(MTA logo acima)] * ds*,   s* = |d|/MTA - 1.
//            Refaz só a recursão escalar do saldo. Decisões que viram juntas (V entre os
//            thresholds: d se repete data após data) contam como UM salto. Variância ~ 1/w.
enum class MtaMethod { Trigger, Boundary };
// Conjunto em que o funding se compensa. NettingSet: peso Q_C Q_B. Portfolio: líquido do livro,
// peso Q_B (o default de UMA contraparte não encerra o funding do livro).
enum class FundingScope { NettingSet, Portfolio };
// Colateral no FVA. None: F = V. FromCsa: F = V - C_fund, conforme Csa::rehypothecation.
enum class FundingCollateral { None, FromCsa };

struct GenericConfig {
    std::size_t n_paths = 2000;  // cenários (com antithetic, metade é o par -Z; precisa ser par)
    std::uint64_t seed = 20261225;
    bool antithetic = true;
    GridKind grid = GridKind::Monthly;
    FundingScope funding = FundingScope::NettingSet;
    FundingCollateral funding_collateral = FundingCollateral::None;
    OwnCredit own;
    bool survival_weighting = true;             // first-to-default (ver MEDIDAS no topo)
    StepCurve col_spread_rec = flat_curve(0.0);   // pago sobre o colateral recebido, além do numerário
    StepCurve col_spread_post = flat_curve(0.0);  // ganho sobre o colateral entregue
    unsigned n_threads = 0;
    std::size_t batch = 32;         // sorteios por lote: só afeta a divisão do trabalho entre threads
    bool pfe = true;
    double pfe_quantile = 0.975;
    // Largura w da faixa de suavização do MTA, como fração do MTA (ver MtaMethod). 0 = regra
    // contratual exata e derivada pathwise pura. O rounding continua um degrau, sem tratamento
    // (ver groups_with_rounding()).
    double mta_smooth = 0.0;
    MtaMethod mta_method = MtaMethod::Boundary;
    bool vega = false;              // calcula também as vegas (híbrido e fita). Desligado: custo zero
    bool full_correlation = false;  // sorteia e correlaciona TODOS os fatores (só para teste/benchmark)
    // Grade mensal com datas de pagamento, fixing e reset em qualquer dia útil: viram nós extras, sem
    // exposição própria (os XVAs continuam integrados nos meses). Sem isto, data fora do mês é erro.
    bool event_nodes = false;
    // Sorteios que não mudam quando a CARTEIRA muda (para comparar dias, ver explain.hpp). Cada
    // cenário tem um browniano fixo por fator do mercado, e a grade só escolhe em que dias olhar.
    // O padrão usa a ordem dos fatores ativos e dos passos: um trade novo troca todos os cenários.
    bool stable_draws = false;
    // Cap e floor de CDI e SOFR 1D: a variância da fórmula inclui o que a taxa anda dentro do mês, que a grade não simula
    // (cap_floor.md §5). false: só a variância dos cenários, para comparar a fórmula com a simulação
    bool intramonth = true;
    // A variância das opções inclui a dos juros, que a calibração desconta da vol cotada (opcoes_de_cambio.md §3).
    // false: só a vol do ativo
    bool option_rate_vol = true;
    // O câmbio fixa num dia e só é pago depois (média, NDF), e os juros andam junto com ele nesse intervalo (asiaticas.md §2).
    // false: o termo puro de cada dia
    bool fixing_lag = true;
    bool path_values = false;        // guarda os VAs de cada cenário em GenericResult::paths (para percentis)
    std::vector<std::size_t> trace;  // cenários a registrar durante run() (depuração)
};

// Estado inicial, e também o tipo do gradiente. curve[c]: f0 (ou spread, se derivada).
struct State {
    std::vector<std::vector<double>> curve;
    std::vector<double> scalar;
};
inline double dot(const State& a, const State& b) {
    double s = 0.0;
    for (std::size_t c = 0; c < a.curve.size(); ++c)
        for (std::size_t j = 0; j < a.curve[c].size(); ++j) s += a.curve[c][j] * b.curve[c][j];
    for (std::size_t x = 0; x < a.scalar.size(); ++x) s += a.scalar[x] * b.scalar[x];
    return s;
}
inline State axpy(const State& a, double e, const State& d) {
    State r = a;
    for (std::size_t c = 0; c < a.curve.size(); ++c)
        for (std::size_t j = 0; j < a.curve[c].size(); ++j) r.curve[c][j] += e * d.curve[c][j];
    for (std::size_t x = 0; x < a.scalar.size(); ++x) r.scalar[x] += e * d.scalar[x];
    return r;
}

// Volatilidades do mercado, e também o tipo do seu gradiente: curve[c][k][d] (vazio nas curvas
// derivadas; d = 0 não é usado) e a vol de cada ativo.
template <class T>
struct VolSet {
    std::vector<std::vector<std::vector<T>>> curve;
    std::vector<T> scalar;              // nível
    std::vector<std::vector<T>> sigma;  // [ativo][faixa]: a vol da faixa. Num gradiente, scalar = sum sigma * vol_shape
};
using VolState = VolSet<double>;
// Só curvas e níveis. O efeito de mexer numa faixa é sigma[x][b] vezes a mudança dela.
inline double dot(const VolState& a, const VolState& b) {
    double s = 0.0;
    for (std::size_t c = 0; c < a.curve.size(); ++c)
        for (std::size_t k = 0; k < a.curve[c].size(); ++k)
            for (std::size_t d = 0; d < a.curve[c][k].size(); ++d) s += a.curve[c][k][d] * b.curve[c][k][d];
    for (std::size_t x = 0; x < a.scalar.size(); ++x) s += a.scalar[x] * b.scalar[x];
    return s;
}

struct NettingSetResult {
    std::string id;
    std::vector<double> epe, ene;            // E[D max(E,0)], E[D max(-E,0)] por data (com CSA)
    std::vector<double> col_rec, col_post;   // sum_g E[D max(C_g,0)], sum_g E[D max(-C_g,0)]
    std::vector<double> pfe;           // quantil de max(V - C, 0), nas datas mensais
    double cva = 0.0, dva = 0.0, colva = 0.0;
    double bcva() const { return cva - dva; }
};
struct FundingResult {
    std::string id;
    std::vector<double> epe, ene;      // E[D max(F,0)], E[D max(-F,0)] (ver FundingCollateral)
    double fca = 0.0, fba = 0.0, fva = 0.0;
};

// O que aconteceu com um grupo de colateral numa data de exposição
enum class MarginStatus : unsigned char {
    Settled,    // todos os trades venceram: o colateral volta
    BeforeMpor, // t < MPOR: ainda não há chamada
    OffSchedule,// fora do calendário de margem
    Unchanged,  // o exigido já era o saldo
    BlockedByMta,
    Called
};
struct MarginCall {
    MarginStatus status = MarginStatus::BeforeMpor;
    double v_lag = 0.0, required = 0.0, before = 0.0, after = 0.0;  // v_lag: MtM em t - MPOR
    bool operator==(const MarginCall&) const = default;
};

struct PathDump {
    std::size_t scenario = 0;
    std::vector<double> z;        // normais independentes (já com o sinal do par)
    std::vector<double> log_b;    // por data da grade
    std::vector<double> spots;    // [ativo ativo][data]
    std::vector<double> mtm;      // [data de exposição][netting set], sem colateral
    std::vector<double> exposure; // [data de exposição][netting set], V - C
    std::vector<double> t, t_node;     // datas de exposição; datas da grade (log_b e spots)
    std::vector<MarginCall> margin;    // [data de exposição][grupo de colateral]
    double cva = 0.0, dva = 0.0, fva = 0.0, colva = 0.0;  // contribuição do cenário
    bool operator==(const PathDump&) const = default;
};

struct GenericResult {
    double cva = 0.0, dva = 0.0, fca = 0.0, fba = 0.0, fva = 0.0, colva = 0.0;
    double cva_se = 0.0, dva_se = 0.0, fva_se = 0.0, colva_se = 0.0;
    double bcva() const { return cva - dva; }
    double total() const { return cva - dva + fca - fba + colva; }  // a deduzir de V(0)
    std::vector<double> t;       // datas de exposição (a última posição é o fim do último intervalo)
    std::vector<double> t_pfe;
    std::vector<NettingSetResult> sets;
    std::vector<FundingResult> funding;
    VolState vcva, vdva, vfva, vcolva;  // d/d vol absoluta (só com GenericConfig::vega e sensibilidades)
    State dcva, ddva, dfva, dcolva;  // gradientes (vazios em SensMode::None)
    double seconds = 0.0;
    unsigned threads = 1;
    std::size_t tape_peak_nodes = 0, tape_bytes = 0;  // maior fita de uma thread; soma das fitas
    std::vector<PathDump> traces;                     // na ordem de config.trace
    std::vector<std::array<double, 4>> paths;         // [cenário]{CVA, DVA, FVA, ColVA}, só com path_values
};

// ---- do perfil ao XVA: tudo o que depende de spread entra aqui, linear nos perfis --------
struct XvaCurves {
    std::vector<StepCurve> hazard;  // por netting set
    std::vector<double> lgd;
    OwnCredit own;
    FundingCurves fund;
    StepCurve col_rec = flat_curve(0.0), col_post = flat_curve(0.0);
    bool survival_weighting = true;
    FundingScope scope = FundingScope::NettingSet;
};

// Peso de cada data em cada medida. O MESMO vetor pondera os caminhos (adjoint) e os perfis.
struct XvaWeights {
    std::vector<double> cva, dva, rec, post;  // [data][netting set]
    std::vector<double> borrow, lend;         // [data][conjunto de funding]
};
inline XvaWeights xva_weights(const std::vector<double>& t, const XvaCurves& c) {
    const std::size_t E = t.size() - 1, N = c.hazard.size();
    XvaWeights w;
    for (std::size_t e = 0; e < E; ++e) {
        const double dt = t[e + 1] - t[e];
        const double qb = std::exp(-c.own.hazard.integral(t[e])), qb1 = std::exp(-c.own.hazard.integral(t[e + 1]));
        const double sb = c.fund.borrow.at(t[e]) * dt, sl = c.fund.lend.at(t[e]) * dt;
        const double wb = c.survival_weighting ? qb : 1.0;
        for (std::size_t n = 0; n < N; ++n) {
            const double qc = std::exp(-c.hazard[n].integral(t[e])), qc1 = std::exp(-c.hazard[n].integral(t[e + 1]));
            const double wc = c.survival_weighting ? qc : 1.0;
            w.cva.push_back(c.lgd[n] * (qc - qc1) * wb);
            w.dva.push_back(c.own.lgd * (qb - qb1) * wc);
            w.rec.push_back(c.col_rec.at(t[e]) * dt * wc * wb);
            w.post.push_back(c.col_post.at(t[e]) * dt * wc * wb);
            if (c.scope == FundingScope::NettingSet) {
                w.borrow.push_back(sb * wc * wb);
                w.lend.push_back(sl * wc * wb);
            }
        }
        if (c.scope == FundingScope::Portfolio) {
            w.borrow.push_back(sb * wb);
            w.lend.push_back(sl * wb);
        }
    }
    return w;
}

struct XvaMeasures {
    double cva = 0.0, dva = 0.0, fca = 0.0, fba = 0.0, colva = 0.0;
    double fva() const { return fca - fba; }
    double bcva() const { return cva - dva; }
    double total() const { return cva - dva + fca - fba + colva; }
    XvaMeasures& operator+=(const XvaMeasures& o) {
        cva += o.cva, dva += o.dva, fca += o.fca, fba += o.fba, colva += o.colva;
        return *this;
    }
};
inline XvaMeasures operator-(const XvaMeasures& a, const XvaMeasures& b) {
    return {a.cva - b.cva, a.dva - b.dva, a.fca - b.fca, a.fba - b.fba, a.colva - b.colva};
}
struct XvaIntegral {
    XvaMeasures total;
    std::vector<XvaMeasures> sets;     // sem fca/fba
    std::vector<XvaMeasures> funding;  // só fca/fba, por conjunto de funding
};
// XVA dos perfis de `r` (r.t, r.sets, r.funding) com as curvas dadas, sem simular
inline XvaIntegral integrate(const GenericResult& r, const XvaCurves& c) {
    const std::size_t N = r.sets.size(), U = r.funding.size(), E = r.t.size() - 1;
    if (c.hazard.size() != N || c.lgd.size() != N || U != (c.scope == FundingScope::Portfolio ? 1 : N))
        throw std::invalid_argument("integrate: curvas de outro portfolio ou de outro FundingScope");
    const XvaWeights w = xva_weights(r.t, c);
    XvaIntegral o;
    o.sets.resize(N);
    o.funding.resize(U);
    for (std::size_t e = 0; e < E; ++e) {
        for (std::size_t n = 0; n < N; ++n) {
            const auto& p = r.sets[n];
            o.sets[n].cva += w.cva[e * N + n] * p.epe[e];
            o.sets[n].dva += w.dva[e * N + n] * p.ene[e];
            o.sets[n].colva += w.rec[e * N + n] * p.col_rec[e] - w.post[e * N + n] * p.col_post[e];
        }
        for (std::size_t u = 0; u < U; ++u) {
            o.funding[u].fca += w.borrow[e * U + u] * r.funding[u].epe[e];
            o.funding[u].fba += w.lend[e * U + u] * r.funding[u].ene[e];
        }
    }
    for (const auto& s : o.sets) o.total += s;
    for (const auto& s : o.funding) o.total += s;
    return o;
}

// Cada período de cada perna vira um trade sozinho: f(trade, indexador, pagamento, amortização). A soma deles é o
// trade. O principal que a perna de um período devolve no fim sai no fluxo ao lado, e sobra só a amortização.
template <class F>
void split_periods(const GenericTrade& t, const std::string& numeraire, F&& f) {
    auto periods = [](const auto& l, auto&& g) {  // g(período, início, saldo com sinal, amortização com sinal)
        double N = l.notional, S = l.start;
        for (std::size_t j = 0; j < l.pay_dates.size(); ++j) {
            const double am = !l.amort.empty() ? std::copysign(l.amort[j], l.notional) : j + 1 == l.pay_dates.size() ? N : 0.0;
            if (l.pay_dates[j] > 0.0) g(j, S, N, am);
            N -= am, S = l.pay_dates[j];
        }
    };
    auto piece = [&] {
        GenericTrade x;
        x.id = t.id, x.csa = t.csa, x.extinguisher = t.extinguisher, x.reference = t.reference;
        return x;
    };
    for (const auto& q : t.flows) {
        GenericTrade x = piece();
        x.flows = {q};
        f(std::move(x), !q.scalar.empty() ? q.scalar : q.curve == numeraire ? "PRE" : q.curve, q.t_pay, 0.0);
    }
    for (const auto& l : t.cdi)
        periods(l, [&](std::size_t j, double S, double N, double am) {
            GenericTrade x = piece();
            GenericCdiLeg one = l;
            one.notional = N, one.start = S, one.pay_dates = {l.pay_dates[j]}, one.amort.clear();
            if (S > 0.0) one.accrued = 1.0;
            x.cdi = {one};
            if (N != am) x.flows = {{numeraire, l.pay_dates[j], am - N, "", {}, {}}};
            f(std::move(x), std::string("CDI"), l.pay_dates[j], &l == t.cdi.data() ? std::fabs(am) : 0.0);
        });
    for (const auto& l : t.floats)
        periods(l, [&](std::size_t j, double S, double N, double am) {
            GenericTrade x = piece();
            GenericFloatLeg one = l;
            one.notional = N, one.start = S, one.pay_dates = {l.pay_dates[j]}, one.amort.clear();
            if (S > 0.0) one.accrued = 1.0;
            one.alpha = {l.period_alpha(j, S, l.pay_dates[j])};
            one.fixings.clear();
            if (j < l.fixings.size()) one.fixings = {l.fixings[j]};
            x.floats = {one};
            if (l.principal && N != am) x.flows = {{numeraire, l.pay_dates[j], am - N, l.scalar, {}, {}}};
            f(std::move(x), l.curve == numeraire ? std::string("CDI") : l.curve, l.pay_dates[j], 0.0);
        });
}

inline bool has_extinguisher(const GenericNettingSet& s) {
    return std::any_of(s.trades.begin(), s.trades.end(), [](const GenericTrade& t) { return t.extinguisher.has_value(); });
}
// O crédito muda os perfis de exposição, e não só os pesos? Então não basta reintegrar.
inline bool has_reference(const GenericNettingSet& s) {
    return std::any_of(s.trades.begin(), s.trades.end(), [](const GenericTrade& t) { return t.reference.has_value(); });
}
inline bool credit_dependent(const GenericNettingSet& s) { return s.fx_jump.on() || !s.references.empty() || has_extinguisher(s) || has_reference(s); }

// =============================================================================
//  2. O motor
// =============================================================================
class GenericEngine {
public:
    GenericEngine(GenericMarket mkt, std::vector<GenericNettingSet> sets, FundingCurves fund, GenericConfig cfg)
        : mkt_(std::move(mkt)), book_(std::move(sets)), fund_(std::move(fund)), cfg_(std::move(cfg)) {
        const auto t0 = std::chrono::steady_clock::now();
        if (const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_; !pm.smiles.empty())
            for (auto& s : book_)
                for (auto& t : s.trades)
                    for (auto& f : t.flows) f.vol_scale = smile_scale(pm, f);
        make_worlds();
        validate_market();
        validate_credit();
        compile_dates_and_groups();
        compile_factors();
        compile_trades();
        compile_exercise();
        compile_weights();
        compile_seconds_ = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }

    // ---- diagnóstico -----------------------------------------------------------
    const GenericMarket& market() const { return mkt_; }
    const GenericConfig& config() const { return cfg_; }
    const std::vector<GenericNettingSet>& netting_sets() const { return book_; }
    const FundingCurves& funding_curves() const { return fund_; }
    // As curvas desta rodada, para integrate(), cr01(), own_cr01(), ftp01() e col_spread01(). Com extinguisher, os perfis
    // também dependem do crédito: integrate() com outra hazard e cr01() ficam incompletos (sensitivity_rows refaz a conta)
    XvaCurves xva_curves() const {
        XvaCurves c;
        for (const auto& s : book_) c.hazard.push_back(s.hazard), c.lgd.push_back(s.lgd);
        c.own = cfg_.own;
        c.fund = fund_;
        c.col_rec = cfg_.col_spread_rec;
        c.col_post = cfg_.col_spread_post;
        c.survival_weighting = cfg_.survival_weighting;
        c.scope = cfg_.funding;
        return c;
    }
    // Fronteira de exercício das americanas, por nó, no câmbio. Uma linha por fluxo, na ordem da carteira. A put se exerce abaixo
    // dela, a call, acima. Longe de tudo (1e300 ou 0): não vale exercer
    std::vector<std::vector<double>> exercise_boundaries() const {
        std::vector<std::vector<double>> out;
        for (std::size_t b = 0; b < barriers_.size(); ++b) {
            if (!barriers_[b].american) continue;
            out.emplace_back();
            for (std::size_t i = 0; i <= barriers_[b].end; ++i) {
                const double e = edge_[b * nodes_.size() + i];
                out.back().push_back(e > 500.0 ? 1e300 : e < -500.0 ? 0.0 : std::exp(e));
            }
        }
        return out;
    }
    double compile_seconds() const { return compile_seconds_; }
    std::size_t n_nodes() const { return nodes_.size(); }
    const std::vector<int>& nodes() const { return nodes_; }  // datas da grade, em dias úteis
    std::size_t n_factors() const { return n_active_; }
    const std::vector<std::string>& factor_names() const { return factors_; }  // ativos primeiro
    const std::vector<double>& cholesky_factor() const { return L_; }
    double node_time(std::size_t i) const { return nodes_[i] / double(kDaysPerYear); }
    // Grupos de colateral com rounding > 0: a derivada pathwise não vê esses degraus
    std::vector<std::string> groups_with_rounding() const {
        std::vector<std::string> out;
        for (const auto& g : groups_)
            if (g.csa.rounding > 0.0) out.push_back(g.name);
        return out;
    }
    // Grupos de colateral, na ordem de PathDump::margin
    struct GroupInfo {
        std::string name;
        std::size_t set;
        Csa csa;
    };
    std::vector<GroupInfo> collateral_groups() const {
        std::vector<GroupInfo> out;
        for (const auto& g : groups_) out.push_back({g.name, g.ns, g.csa});
        return out;
    }
    std::size_t ring_rows() const { return ring_; }  // linhas da janela circular do MPOR
    bool curve_active(std::size_t c) const { return curve_on_[c]; }
    bool scalar_active(std::size_t x) const { return scalar_on_[x]; }
    std::size_t active_buckets() const { return Mact_; }
    // Entradas com sensibilidade não trivial: baldes das curvas ativas até o horizonte e ativos
    std::size_t n_risk_factors() const {
        std::size_t n = 0;
        for (std::size_t c = 0; c < mkt_.curves.size(); ++c) n += curve_on_[c] ? Mact_ : 0;
        for (bool b : scalar_on_) n += b;
        return n;
    }
    State state() const {
        State s;
        for (const auto& c : mkt_.curves) s.curve.push_back(c.derived() ? c.spread : c.f0);
        for (const auto& x : mkt_.scalars) s.scalar.push_back(x.S0);
        return s;
    }
    VolState vols() const { return vols_of(mkt_); }
    static VolState vols_of(const GenericMarket& m) {
        VolState v;
        for (const auto& c : m.curves) v.curve.push_back(c.vol);
        for (const auto& x : m.scalars) {
            v.scalar.push_back(x.vol);
            auto& g = v.sigma.emplace_back();
            for (std::size_t b = 0; b < x.vol_steps(); ++b) g.push_back(x.sigma(b));
        }
        return v;
    }
    VolState zero_vols() const {
        VolState v = vols();
        for (auto& c : v.curve)
            for (auto& row : c) std::fill(row.begin(), row.end(), 0.0);
        std::fill(v.scalar.begin(), v.scalar.end(), 0.0);
        for (auto& g : v.sigma) std::fill(g.begin(), g.end(), 0.0);
        return v;
    }
    // O mesmo motor com as vols em vol + eps * dir. A vol muda drift, quanto e K: recompila tudo.
    GenericEngine with_vols(const VolState& dir, double eps) const {
        GenericMarket m = mkt_;
        for (std::size_t c = 0; c < m.curves.size(); ++c)
            for (std::size_t k = 0; k < m.curves[c].vol.size(); ++k)
                for (std::size_t d = 0; d < m.curves[c].vol[k].size(); ++d) m.curves[c].vol[k][d] += eps * dir.curve[c][k][d];
        for (std::size_t x = 0; x < m.scalars.size(); ++x) {
            auto& sc = m.scalars[x];
            sc.vol += eps * dir.scalar[x];
            if (dir.sigma.empty() || std::all_of(dir.sigma[x].begin(), dir.sigma[x].end(), [](double v) { return v == 0.0; })) continue;
            std::vector<double> g;
            for (std::size_t b = 0; b < sc.vol_steps(); ++b) g.push_back(sc.sigma(b) + eps * dir.sigma[x][b]);
            set_vol_term(sc, sc.vol_shape.edges, g);
        }
        return GenericEngine(std::move(m), book_, fund_, cfg_);
    }
    // O mesmo motor com outro crédito ou outros trades
    GenericEngine with_sets(std::vector<GenericNettingSet> sets) const { return GenericEngine(mkt_, std::move(sets), fund_, cfg_); }
    State zero_state() const {
        State s = state();
        for (auto& c : s.curve) std::fill(c.begin(), c.end(), 0.0);
        std::fill(s.scalar.begin(), s.scalar.end(), 0.0);
        return s;
    }

    // Estado do mercado simulado numa data, para inspeção e testes
    struct MarketView {
        const GenericEngine* eng;
        std::size_t node;
        double log_b;
        const std::vector<std::vector<double>>* f;
        const std::vector<double>* spot_hist;
        // P_c(t_node, T), T em dias
        double bond(std::size_t c, int day) const {
            const std::size_t b0 = eng->mkt_.base_of(c);
            auto fw = [&](std::size_t j) {
                return (*f)[b0][j] + (eng->mkt_.curves[c].derived() ? eng->mkt_.curves[c].spread[j] : 0.0);
            };
            double s = 0.0;
            for (int d = eng->nodes_[node]; d < day;) {
                const int j = d / kDaysPerBucket, e = std::min(day, (j + 1) * kDaysPerBucket);
                s += fw(static_cast<std::size_t>(j)) * (e - d) / double(kDaysPerYear);
                d = e;
            }
            return std::exp(-s);
        }
        double spot(std::size_t x) const { return (*spot_hist)[x * eng->nodes_.size() + node]; }
    };
    // Simula o cenário `s` e chama obs(MarketView) em cada data. Não precifica.
    void observe_scenario(std::size_t s, const std::function<void(const MarketView&)>& obs) const {
        Work<double> w(*this);
        draw(w, s);
        start(w, state());
        for (std::size_t i = 0; i < nodes_.size(); ++i) {
            if (i) advance(w, i - 1);
            obs(MarketView{this, i, w.lnB[i], &w.f, &w.S});
        }
    }

    // Um cenário isolado, bit a bit igual ao que run() calculou para ele.
    PathDump dump_path(std::size_t scenario) const {
        if (scenario >= cfg_.n_paths) throw std::out_of_range("dump_path: cenario inexistente");
        Work<double> w(*this);
        PathDump d;
        draw(w, scenario);
        start(w, state());
        forward(w, scenario, nullptr, nullptr, &d);
        return d;
    }

    // `st`: estado inicial alternativo (bump). A compilação não depende de f0 nem de S0.
    GenericResult run(SensMode mode = SensMode::None, const State* st = nullptr) const {
        const auto t0 = std::chrono::steady_clock::now();
        if (mode != SensMode::None && (mkt_.pricing || std::any_of(mkt_.scalars.begin(), mkt_.scalars.end(), [](const auto& x) { return x.zero_drift; })))
            throw std::invalid_argument("GenericEngine: vol de apreco separada e drift zero sao so para PFE, sem sensibilidades");
        const State s0 = st ? *st : state();
        for (double x : s0.scalar)
            if (!(x > 0.0)) throw std::invalid_argument("GenericEngine: spot inicial precisa ser > 0");
        const std::size_t draws = cfg_.antithetic ? cfg_.n_paths / 2 : cfg_.n_paths;
        const std::size_t n_blocks = (draws + cfg_.batch - 1) / cfg_.batch;
        unsigned nt = cfg_.n_threads ? cfg_.n_threads : std::max(1u, std::thread::hardware_concurrency());
        nt = static_cast<unsigned>(std::min<std::size_t>(nt, n_blocks));

        GenericResult r;
        r.threads = nt;
        r.traces.resize(cfg_.trace.size());
        if (cfg_.path_values) r.paths.resize(cfg_.n_paths);
        if (cfg_.pfe && mode != SensMode::FullTape) pfe_alloc(r);
        std::vector<float> pfe(cfg_.pfe && mode != SensMode::FullTape ? cfg_.n_paths * sets_.size() * n_pfe_ : 0);

        // Cada lote tem o seu acumulador, e os lotes são somados EM ORDEM: o resultado é
        // bit a bit o mesmo com qualquer número de threads.
        const std::vector<double> edges = st && !edge_.empty() ? exercise_edges(s0) : edge_;
        Acc total(*this, mode);
        std::map<std::size_t, std::unique_ptr<Acc>> pending;
        std::size_t next_merge = 0;
        std::mutex mu;
        std::atomic<std::size_t> next{0};
        std::vector<std::exception_ptr> errors(nt);
        std::vector<aad::TapeStats> tapes(nt);

        auto worker = [&](unsigned id) {
            try {
                std::unique_ptr<TapeRunner> tape;
                std::unique_ptr<Work<double>> w;
                if (mode == SensMode::FullTape)
                    tape = std::make_unique<TapeRunner>(*this, s0);
                else
                    w = std::make_unique<Work<double>>(*this), w->edge = edges;
                std::unique_ptr<PathAdjoint> pa;
                if (mode == SensMode::Hybrid) pa = std::make_unique<PathAdjoint>(*this);
                for (std::size_t b; (b = next++) < n_blocks;) {
                    auto acc = std::make_unique<Acc>(*this, mode);
                    const std::size_t e = std::min(draws, (b + 1) * cfg_.batch);
                    for (std::size_t p = b * cfg_.batch; p < e; ++p) {
                        Vec m{};
                        const std::size_t legs = cfg_.antithetic ? 2 : 1;
                        for (std::size_t q = 0; q < legs; ++q) {
                            const std::size_t s = p * legs + q;
                            Vec v;
                            if (tape) {
                                v = tape->path(s, *acc);
                            } else {
                                if (q == 0)
                                    draw(*w, s);
                                else
                                    for (double& x : w->z) x = -x;  // o par -Z reusa o mesmo sorteio
                                start(*w, s0);
                                PathDump* dump = nullptr;
                                for (std::size_t k = 0; k < cfg_.trace.size(); ++k)
                                    if (cfg_.trace[k] == s) dump = &r.traces[k];
                                v = forward(*w, s, acc.get(), pa.get(), dump, pfe.empty() ? nullptr : pfe.data());
                                if (pa) {
                                    pa->sweep_collateral(*this);
                                    if (cfg_.vega) {
                                        scatter_path_back(*w, *pa, *acc);
                                    } else {
                                        start(*w, s0);
                                        scatter_path(*w, *pa, *acc);
                                    }

                                }
                            }
                            if (cfg_.path_values) r.paths[s] = v;
                            for (std::size_t j = 0; j < kMeasures; ++j) m[j] += v[j] / static_cast<double>(legs);
                        }
                        for (std::size_t j = 0; j < kMeasures; ++j) {
                            acc->m1[j] += m[j];
                            acc->m2[j] += m[j] * m[j];
                        }
                    }
                    std::lock_guard<std::mutex> lock(mu);
                    pending[b] = std::move(acc);
                    for (auto it = pending.find(next_merge); it != pending.end(); it = pending.find(next_merge)) {
                        total.add(*it->second);
                        pending.erase(it);
                        ++next_merge;
                    }
                }
                if (tape) tapes[id] = tape->tape.stats();
            } catch (...) {
                errors[id] = std::current_exception();
                next = n_blocks;
            }
        };
        std::vector<std::thread> pool;
        for (unsigned i = 0; i < nt; ++i) pool.emplace_back(worker, i);
        for (auto& th : pool) th.join();
        for (auto& e : errors)
            if (e) std::rethrow_exception(e);

        finish(r, total, mode, s0, draws, pfe);
        for (const auto& ts : tapes) {
            r.tape_peak_nodes = std::max(r.tape_peak_nodes, ts.peak_nodes);
            r.tape_bytes += ts.capacity_bytes;
        }
        r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return r;
    }

private:
    static constexpr double kKnownRate = 1e-18;  // cap e floor: com variância abaixo disto, a taxa já é conhecida
    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;
    enum Measure : std::size_t { kCva, kDva, kFva, kCol, kMeasures };
    using Vec = std::array<double, kMeasures>;  // um peso, adjunto ou valor por medida
    static void axpy4(Vec& a, const Vec& b, double x) {
        for (std::size_t m = 0; m < kMeasures; ++m) a[m] += b[m] * x;
    }
    // Por nó i e fixing j: variância de ln c até j (vc) e covariância com ln X (h); por nó, variância de ln X até o fim (vx).
    // `bridge`: a da ponte browniana dos fixings entre nós
    template <class T>
    struct RatioVar {
        std::vector<T> vc, h, vx, bridge;
    };
    // Por nó i e fixing j: e^{variância até j} - 1 de cada ativo, o mesmo da covariância, e as pontes brownianas
    template <class T>
    struct DailyVar {
        std::vector<T> gu, gv, guv, bu, bv;
    };
    struct TapeVol {  // só na fita com vega: vols e o que se calcula delas, antes da marca
        VolSet<aad::Number> vol;
        std::vector<std::vector<aad::Number>> mu, K;
        std::vector<RatioVar<aad::Number>> ratio;
        std::vector<DailyVar<aad::Number>> daily;
        std::vector<std::vector<aad::Number>> rate;  // variância de ln R, por nó
        std::vector<std::vector<aad::Number>> cov;   // RateCov::var
        std::vector<std::vector<aad::Number>> fwd;   // variância de ln F das europeias, por nó
    };

    // ---- trade compilado -------------------------------------------------------
    enum class FlowKind : std::uint8_t { Fixed, Scalar, Option, Log, Asian, Ratio, Daily, Credit, Cash };  // Credit: s_dom é o slot da hazard
    struct Flow {
        FlowKind kind = FlowKind::Fixed;
        bool fx = false;       // forward pela razão de títulos (senão, e^{mu (T-t)})
        std::uint32_t pay = 0, fix = 0;                 // índices de nó
        std::uint32_t s_pay = kNone, s_for = kNone, s_dom = kNone;  // slots de desconto
        std::uint32_t x = kNone;
        double a = 0.0, strike = 0.0, mu = 0.0, w = 1.0;  // w = +1 call, -1 put
        std::uint32_t log = kNone;  // índice em logs_
        std::uint32_t asian = kNone;  // índice em asians_
        bool option = false;          // só em Asian
        std::uint32_t phi = kNone;    // salto do câmbio: fator por nó, em phi_
        double known = 1.0;           // só em Asian e Daily: escala do que já fixou até hoje
        std::uint32_t ratio = kNone;  // índice em ratios_ (Daily: em dailies_)
        RatioFx rfx = RatioFx::Fixed;
        double vs = 1.0;              // smile: multiplica a variância que apreça a opção
        std::uint32_t fwd = kNone;    // só em Option: índice em forwards_
        std::uint32_t cov = kNone;    // só em Asian, Ratio e Daily com opção: índice em covs_
        std::uint32_t bar = kNone;    // só em Option: índice em barriers_
        double level = 0.0;           // a barreira
        std::uint32_t look = kNone;   // só em Option: índice em lookbacks_
        std::uint32_t phi0 = kNone;   // só em lookback: como phi, sem default nenhum. O extremo foi visto antes do salto
        std::uint32_t lag = kNone, lag_y = kNone;  // Scalar, Option, Asian e Daily: atraso do fixing de cada ativo, índices em covs_
    };
    // O que os JUROS somam às variâncias de uma opção sobre vários fixings, por canal, nó i e fixing j. A parte só dos ativos
    // continua onde estava. Com a^(x,d)(m) = o quanto cada fator mexe, no passo m, em ln do forward de x para o dia d
    // (+ carga da curva do numerário, - carga da estrangeira, + sigma), cada canal é uma soma de  sum_m tau b1' R b2:
    //   Asian   0: a_j . A_j      1: a_j . a_L     2: a_L . a_L          (1 e 2 só com strike flutuante; L: o dia do strike)
    //   Ratio   0: c_j . C_j      1: c_j . y_L     2: y_L . y_L          (c = x - y; L: o último fixing)
    //   Daily   0: x_j . X_j      1: y_j . Y_j     2: ( x_j . Y_j + y_j . X_j ) / 2
    //   Scalar  0: a_j . ( n_T - n_j )     o atraso do fixing: n = carga da curva do numerário, T = `last` = o pagamento.
    //                                      O termo do dia j, visto de t, vira  F_j e^{-c}
    // Maiúscula: a média de a_k com pesos w_j em k = j e 2 w_k em k > j. É o que a soma dupla dos segundos momentos pede. Com os
    // pesos do contrato no lugar dos pesos vezes o forward, a tabela não depende do caminho, e o custo por caminho segue linear.
    struct RateCov {
        FlowKind kind = FlowKind::Asian;
        std::vector<std::uint32_t> assets;
        std::vector<int> day;
        std::vector<double> w;
        int last = 0;
        std::uint32_t end = 0;        // nós antes do último dia
        std::vector<double> var;      // [canal][nó][fixing]
        std::vector<double> boost;    // Asian: e^{var}, e Scalar: e^{-var}, para não refazer a exponencial em cada caminho (sem smile)
        std::size_t begin = 0;        // posição em Acc::conv
        std::size_t channels() const { return kind == FlowKind::Scalar || (kind == FlowKind::Asian && last == 0) ? 1 : 3; }
        std::size_t at(std::size_t ch, std::size_t i, std::size_t j) const { return (ch * end + i) * day.size() + j; }
    };
    struct BarrierState {             // a probabilidade de não ter tocado, por nó, é Work::alive
        std::uint32_t x = 0, end = 0;
        double lnH = 0.0;
        bool up = false, in = false, daily = false;
        bool american = false;        // a barreira é a fronteira de exercício, uma por nó: Work::edge. Vivo = ainda não exercida
        double K = 0.0;
        std::uint32_t flow = kNone;
        double side() const { return up ? 1.0 : -1.0; }
    };
    struct LookbackState {            // ln do extremo até cada nó é Work::peak
        std::uint32_t x = 0, end = 0;
        bool max = false, floating = false, daily = false;
        double extreme = 0.0;
        double side() const { return max ? 1.0 : -1.0; }
    };
    struct ForwardVar {               // variância de ln F(t, fixing) = ln S + ln P_for - ln P_dom que ainda falta, por nó
        std::uint32_t x = 0, end = 0;
        std::vector<double> var;
        std::size_t begin = 0;        // posição em Acc::conv
    };
    struct RatioFlow {
        struct Span {
            std::uint32_t left = 0, right = 0;           // nós de início e fim do trecho
            std::uint32_t l_log = kNone, r_log = kNone;  // E_t[ e^{D_T} c(nó) X ], em logs_
        };
        struct Fix {
            int day = 0;
            double w = 0.0, u = 0.0;
            std::uint32_t span = 0, a = 0, b = 0;
        };
        std::uint32_t x = 0, y = 0;  // S e S_per
        std::uint32_t base = kNone;  // E_t[ e^{D_T} X ], em logs_ (Fixed: o título)
        double known = 0.0, vs = 1.0;
        std::uint32_t cov = kNone;   // índice em covs_
        std::vector<Span> spans;
        std::vector<Fix> fix;
    };
    // Média: cada fixing fica entre dois nós (u: fração do caminho) e dentro de um mês (span)
    struct AsianFlow {
        struct Span {
            std::uint32_t left = 0, right = 0;  // nós de início e fim do mês
            std::uint32_t l_dom = kNone, l_for = kNone, r_dom = kNone, r_for = kNone;
        };
        struct Fix {
            int day = 0;
            double w = 0.0, u = 0.0, var = 0.0;  // var = (b-a) u (1-u), em anos
            std::uint32_t span = 0, a = 0, b = 0;
        };
        double known = 0.0;  // soma do que fixou até hoje
        bool floating = false;
        Fix last;            // strike flutuante: S(t_fix), com peso 1
        std::vector<Span> spans;
        std::vector<Fix> fix;
        std::vector<double> growth;  // [dias à frente] (vol constante) ou [dia] (por prazo): e^{variância} - 1
    };
    // Soma de peso (c - K) X, dia a dia:  u = peso C,  v = K peso X,  com as mesmas datas nos dois
    struct DailyFlow {
        std::uint32_t x = 0, y = 0;  // C e X
        double known = 0.0;          // o que já fixou, em R$, com sinal
        double vs = 1.0;
        std::uint32_t cov = kNone;   // índice em covs_
        AsianFlow u, v;
    };
    // Fluxo lognormal: a * exp( sum_j c_j L_j ) pago em T, em que cada L_j é o log de uma
    // quantidade descontada cuja esperança é um título:
    //     D_x = -int_t^x r_num           E_t e^{D_x} = P_num(t,x)
    //     Q_x = D_x + ln S(x)            E_t e^{Q_x} = S(t) P_for(t,x)
    //  Como tudo é gaussiano,  E_t[ e^{sum c_j L_j} ] = prod_j (E_t e^{L_j})^{c_j} * e^{K(t)},
    //     K(t) = 1/2 ( Var_t[sum c_j L_j] - sum c_j Var_t[L_j] )     determinístico, por nó.
    //  CDI com leverage p em [S,T]:   (1-p) D_T + p D_S
    //  Reset S(u)/S(s) pago em T:     D_T + (Q_u - D_u) - (Q_s - D_s)
    //  O gradiente continua sendo valor * c_j em cada título: o adjoint não precisa de fita.
    struct LogTerm {
        double c = 0.0;
        std::uint32_t node = 0;
        bool index = false;            // Q (true) ou D (false)
        std::uint32_t slot = kNone;
        std::uint32_t x = kNone;       // ativo de Q
    };
    struct LogFlow {
        std::vector<LogTerm> terms;
        std::vector<double> K;         // por nó
        std::size_t begin = 0, nodes = 0;  // posição em Acc::conv; nós antes do pagamento
    };
    struct CdiLeg {
        std::uint32_t begin = 0, end = 0;
        std::vector<std::uint32_t> reset;  // por nó: último pagamento <= nó (0 = hoje)
        std::vector<double> n;             // por nó: saldo * g do período (* accrued, se reset = hoje)
    };
    // Um período de GenericFloatLeg:  V(t) = X(t) P_f(t,E) ( a e^g + b ),  g = ln R esperado em t
    struct FloatFlow {
        std::uint32_t pay = 0, start = 0;   // nós
        std::uint32_t fix = kNone;          // Term: nó do fixing. kNone: 1D
        std::uint32_t x = kNone, p = 0, proj = kNone;  // câmbio, curva de projeção, posição em proj_ (1D)
        std::uint32_t s_pay = kNone, s_end = kNone, s_start = kNone;  // P_f(E), P_p(E), P_p(S)
        double a = 0.0, b = 0.0;            // a = 0: taxa já conhecida
        std::uint32_t phi = kNone;
        std::uint32_t opt = kNone;          // cap e floor: índice em caplets_.  V = X P_f(t,E) a w ( e^g N(w d1) - strike N(w d2) )
        double strike = 0.0, w = 1.0;
    };
    struct Caplet {
        std::uint32_t c = 0, end = 0, start = 0, pay = 0;  // curva-base; nó em que R fica conhecido; nós do período
        std::vector<double> var;                           // por nó: variância de ln R que ainda falta
        std::size_t begin = 0;                             // posição em Acc::conv
        bool continuous = false;                           // conta também o que a taxa anda dentro do mês
    };
    struct TradeC {
        std::uint32_t ns = 0, group = kNone, maturity = 0;
        std::uint32_t f0 = 0, f1 = 0, l0 = 0, l1 = 0, r0 = 0, r1 = 0;
        std::uint32_t alive = kNone;  // extinguisher: 1 / sobrevivência até cada nó, em alive_
        double share = 1.0;           // Role::share
    };
    struct Slot {  // um fator de desconto distinto (curva, vencimento), calculado 1x por data
        std::uint32_t curve = 0, node = 0, bucket = 0;
        double theta = 0.0;
    };
    struct Group {
        Csa csa;
        std::string name;  // netting set / CSA
        std::uint32_t ns = 0;
        std::vector<std::uint32_t> trades;
        std::optional<double> balance;
        std::vector<std::uint32_t> lag;      // por data de exposição: nó t - MPOR (kNone se t < MPOR)
        std::vector<char> can_call;          // por data de exposição: há chamada de margem?
        std::vector<std::uint32_t> used_by;  // por nó: data de exposição que o usa como defasado
    };

    // ---- memória de trabalho de uma thread ---------------------------------------
    template <class T>
    struct Work {
        explicit Work(const GenericEngine& e)
            : z(e.n_draw_ * (e.nodes_.size() - 1)), W(e.n_draw_), inc(e.Mact_), f(e.mkt_.curves.size()),
              spread(e.mkt_.curves.size()), cum(e.Mact_ + 1), lnS(e.mkt_.scalars.size()), lnB(e.nodes_.size()),
              S(e.mkt_.scalars.size() * e.nodes_.size()), df(e.slots_.size()), ring(e.ring_ * e.trades_.size()),
              held(e.groups_.size()), first(e.trades_.size()), lnBp(e.proj_.size() * e.nodes_.size()), lnR(e.floats_.size()),
              edge(e.edge_.begin(), e.edge_.end()), alive(e.barriers_.size() * e.nodes_.size(), T(1.0)), peak(e.lookbacks_.size() * e.nodes_.size()),
              peak_at(e.lookbacks_.size() * e.nodes_.size(), kNone), lnU(e.lookbacks_.empty() ? 0 : 2 * e.mkt_.scalars.size() * (e.nodes_.size() - 1)) {}
        std::vector<double> z, W, inc;        // z: [fator][passo]
        std::vector<std::vector<T>> f;        // só curvas-base ativas
        std::vector<std::vector<T>> spread;   // só curvas derivadas ativas
        std::vector<T> cum, lnS, lnB, S, df;  // S: [ativo][nó]
        std::vector<T> ring;                  // [nó % linhas][trade]
        std::vector<T> held;
        // Só em MtaMethod::Boundary: o que é preciso para refazer o saldo do caminho em double
        struct Margin {
            T v{};                                // MtM defasado
            double after = 0.0;                   // saldo depois da chamada
            bool call_date = false, dead = false; // há chamada; todos os trades venceram
        };
        std::vector<T> init;                  // saldo inicial de cada grupo
        std::vector<Margin> margin;           // [exposição][grupo]
        std::vector<T> weight;                // [netting set]: World::Path na data corrente
        std::vector<double> path;             // [exposição][netting set]: o mesmo, guardado para refazer o saldo
        std::vector<double> net, fnet, disc;  // E [exposição][netting set], F [exposição][funding], D [exposição]
        std::vector<std::uint32_t> first;     // primeiro fluxo ainda por pagar de cada trade
        std::vector<T> lnBp;                  // [proj_][nó]: conta que capitaliza a curva de projeção
        std::vector<T> avg;                   // termos da média que ainda não fixaram (peso x forward)
        std::vector<T> lnR;                   // por FloatFlow Term: ln R, gravado no nó do fixing
        std::vector<T> edge;                  // [barreira][nó]: ln da fronteira de exercício das americanas
        std::vector<T> alive;                 // [barreira][nó]: probabilidade de não ter tocado até o nó, dado o caminho nos nós
        std::vector<T> peak;                  // [lookback][nó]: ln do máximo (ou mínimo) até o nó
        std::vector<std::uint32_t> peak_at;   // idem: nó em que termina o passo do extremo. 0: o câmbio de hoje; kNone: o já observado
        std::vector<double> lnU;              // [ativo, mínimo ou máximo][passo]: ln do uniforme que sorteia o extremo dentro do passo
        std::vector<double> dvar;             // scatter_asian: derivadas da variância na vol de cada faixa
        const TapeVol* tv = nullptr;
    };

    // Adjuntos do caminho na passada de trás para a frente (vega)
    struct VegaPath {
        explicit VegaPath(const GenericEngine& e)
            : lnP(e.slots_.size()), lnB(e.nodes_.size()), lnS(e.mkt_.scalars.size() * e.nodes_.size()),
              f(e.mkt_.curves.size() * e.Mact_), sumS(e.mkt_.scalars.size()), lnBp(e.proj_.size() * e.nodes_.size()),
              sumBp(e.proj_.size()), lnR(e.floats_.size()) {}
        std::vector<Vec> lnP;  // por título, só da data corrente
        std::vector<Vec> lnB;  // por nó
        std::vector<Vec> lnS;  // [ativo][nó]
        std::vector<Vec> f;    // [curva-base][balde]: adjunto de f_c[j] logo depois do passo corrente
        std::vector<Vec> sumS;
        std::vector<Vec> lnBp, sumBp;  // contas de projeção
        std::vector<Vec> lnR;          // taxas Term: esperam aqui até a passada voltar ao nó do fixing
        Vec sumB{};
    };

    // Pesos do caminho, por medida, para a passada 2
    struct PathAdjoint {
        explicit PathAdjoint(const GenericEngine& e)
            : wV(e.expo_.size() * e.sets_.size()), wF(e.expo_.size() * e.n_fund_),
              wC(e.expo_.size() * e.groups_.size()), slope(wC.size()), carry(wC.size()), wLag(wC.size()),
              slope0(e.groups_.size()), wInit(e.groups_.size()), jump(wC.size()), jump0(e.groups_.size()) {
            if (e.cfg_.vega) vega = std::make_unique<VegaPath>(e);
        }
        std::unique_ptr<VegaPath> vega;
        std::vector<Vec> wV;              // [exposição][netting set]: peso de V via E (CVA e DVA)
        std::vector<double> wF;           // [exposição][funding]: d FVA / d F
        std::vector<Vec> wC;              // [exposição][grupo]: peso DIRETO do saldo C_g em cada medida
        std::vector<double> slope;        // d saldo / d V_lag
        std::vector<double> carry;        // d saldo / d saldo anterior
        std::vector<Vec> wLag;            // peso de V_g(t - MPOR) usado na data de exposição
        std::vector<double> slope0;
        std::vector<Vec> wInit;
        std::vector<Vec> jump, jump0;     // termo de fronteira do MTA: peso de V_lag e do saldo inicial

        // Reverso da recursão  saldo_e = carry * saldo_{e-1} + slope * V_lag,e.  A recursão é
        // uma só; os adjuntos são um por medida, porque E, F e C pesam o saldo de formas diferentes
        // (sem reuso, por exemplo, o colateral recebido entra no CVA e não no FVA).
        void sweep_collateral(const GenericEngine& en) {
            const std::size_t E = en.expo_.size(), G = en.groups_.size();
            for (std::size_t g = 0; g < G; ++g) {
                Vec adj{};
                for (std::size_t e = E; e-- > 0;) {
                    const std::size_t i = e * G + g;
                    for (std::size_t m = 0; m < kMeasures; ++m) {
                        adj[m] += wC[i][m];
                        wLag[i][m] = adj[m] * slope[i] + jump[i][m];
                        adj[m] *= carry[i];
                    }
                }
                for (std::size_t m = 0; m < kMeasures; ++m) wInit[g][m] = (adj[m] + jump0[g][m]) * slope0[g];
            }
        }
    };

    struct Acc {
        Acc(const GenericEngine& e, SensMode m)
            : epe(e.expo_.size() * e.sets_.size()), ene(epe.size()), rec(epe.size()), post(epe.size()),
              epeF(e.expo_.size() * e.n_fund_), eneF(epeF.size()) {
            if (m == SensMode::Hybrid) {
                G.assign(e.mkt_.curves.size() * e.nodes_.size(), Vec{});
                X.assign(e.mkt_.scalars.size(), Vec{});
                edge.assign(e.edge_.size(), Vec{});
                if (e.cfg_.vega) {
                    vol.assign(e.n_vol_, Vec{});
                    mu.assign(e.n_mu_, Vec{});
                    sig.assign(e.sg_.size(), Vec{});
                    conv.assign(e.n_conv_, Vec{});
                }
            }
        }
        std::vector<double> epe, ene, rec, post, epeF, eneF;
        std::vector<Vec> G, X;   // híbrido: adjuntos de G_c(nó) e de ln S0
        std::vector<Vec> edge;   // idem, da fronteira de exercício
        std::vector<Vec> tape;   // fita: adjuntos dos nós antes da marca
        std::vector<Vec> vol, mu, sig, conv;  // vega: s[c][k][d], mu[c][faixa][d], vol do ativo por faixa, K por fluxo e nó
        Vec m1{}, m2{};
        void add(const Acc& o) {
            auto sum = [](std::vector<double>& a, const std::vector<double>& b) {
                for (std::size_t i = 0; i < a.size(); ++i) a[i] += b[i];
            };
            auto sumv = [](std::vector<Vec>& a, const std::vector<Vec>& b) {
                if (a.size() < b.size()) a.resize(b.size(), Vec{});
                for (std::size_t i = 0; i < b.size(); ++i)
                    for (std::size_t m = 0; m < kMeasures; ++m) a[i][m] += b[i][m];
            };
            sum(epe, o.epe), sum(ene, o.ene), sum(rec, o.rec), sum(post, o.post);
            sum(epeF, o.epeF), sum(eneF, o.eneF);
            sumv(G, o.G), sumv(X, o.X), sumv(edge, o.edge), sumv(tape, o.tape);
            sumv(vol, o.vol), sumv(mu, o.mu), sumv(sig, o.sig), sumv(conv, o.conv);
            for (std::size_t m = 0; m < kMeasures; ++m) m1[m] += o.m1[m], m2[m] += o.m2[m];
        }
    };

    // ===========================================================================
    //  Compilação
    // ===========================================================================
    // ---- extinguisher: um netting set por "mundo" -------------------------------------------
    // Dado o mercado, só o estado das referências falta saber, e ele é independente do mercado. Cada combinação de
    // estados vira um netting set, e a média entre elas entra nos pesos das medidas: exata, sem sortear defaults.
    //   Alive  a referência vive                       CVA: q (1 - k)   DVA, FVA e ColVA: q
    //   Joint  quebra no mesmo instante que o cliente  CVA: q k         0        (o colateral ainda é o de antes)
    //   Gone   já tinha quebrado                       CVA: 1 - q       1 - q
    // q: a referência chega viva à data, dado que o cliente chegou. k: parte dos defaults do cliente que a derruba.
    // V do trade vivo: cada fluxo vezes S(T)/S(t), S = exp(-(1 - recovery) x hazard acumulada da referência).
    struct World {
        std::size_t book = 0;
        std::vector<double> cva, other;       // [data], preenchidos por compile_weights
        std::vector<char> state;              // por referência do netting set: 0 vive, 1 junto, 2 já quebrou
        // Referência de CDS: a chance de estar viva muda de cenário para cenário, S = exp(-hazard acumulada nele). O peso é
        // S e^{C} nos mundos em que ela chega viva e 1 - S e^{C} no outro; C: choque comum acumulado, que não houve se o cliente vive
        struct Path {
            std::uint32_t proj = 0, curve = 0;  // conta em proj_ e curva
            bool gone = false;
            std::vector<double> common;         // [data]: C
        };
        std::vector<Path> paths;
    };
    struct Role {               // de um trade num mundo
        double share = 1.0;     // parte do valor que entra na exposição
        bool margin = true;     // entra no colateral
        bool before = false;    // vale pelo câmbio de antes do salto
    };
    struct Reference {
        Extinguisher x;
        bool joint_world = false;
        std::string curve = {};  // referência de CDS: a hazard dela é simulada
    };
    static std::vector<double> merged_edges(const StepCurve& a, const StepCurve& b) {
        std::vector<double> e = a.edges;
        e.insert(e.end(), b.edges.begin(), b.edges.end());
        std::sort(e.begin(), e.end());
        e.erase(std::unique(e.begin(), e.end()), e.end());
        return e;
    }
    // hazard do choque comum: min(joint x hazard do cliente, hazard da referência)
    static StepCurve common_shock(const StepCurve& client, const Extinguisher& x) {
        StepCurve c{merged_edges(client, x.hazard), {}};
        for (std::size_t b = 0; b <= c.edges.size(); ++b) {
            const double t = b ? c.edges[b - 1] : 0.0;
            c.values.push_back(std::min(x.joint * client.at(t), x.hazard.at(t)));
        }
        return c;
    }
    // Fator do câmbio em t, num fluxo que fixa em T, dado o estado da referência. `common`: hazard do choque comum.
    //   Alive  antes de fixar, exp(-J H(t)): o forward conta o salto que ainda pode vir. Depois, o que estava em T
    //   Joint  o mesmo vezes (1 + J), a menos que já tenha fixado
    //   Gone   o salto foi num instante u < t que ninguém guarda: média sobre u. Preserva o forward; perde só a
    //          dispersão de exp(-J H(u)) entre os instantes possíveis
    static double jump_factor(const Reference& r, const StepCurve& common, char state, double t, double T) {
        const double J = r.x.fx_jump.size, s = std::max(std::min(t, T), 0.0);
        const StepCurve& h = r.x.hazard;
        const double A = std::exp(-J * h.integral(s));
        if (state == 0) return A;
        if (state == 1) return t < T - 1e-9 ? A * (1.0 + J) : A;
        auto idio = [&](double u) { return h.integral(u) - common.integral(u); };  // com o cliente vivo
        const double all = -std::expm1(-idio(t));
        if (all < 1e-14) return A * (1.0 + J);
        double sum = 0.0, a = 0.0;
        for (std::size_t b = 0; b <= common.edges.size() && a < s; ++b) {
            const double e = b < common.edges.size() ? std::min(common.edges[b], s) : s;
            const double hi = h.at(a) - common.at(a), k = hi + J * h.at(a), dt = e - a;
            sum += std::exp(-idio(a) - J * h.integral(a)) * hi * (std::fabs(k * dt) < 1e-12 ? dt : -std::expm1(-k * dt) / k);
            a = e;
        }
        return ((1.0 + J) * sum + A * (std::exp(-idio(s)) - std::exp(-idio(t)))) / all;
    }
    // Posição em phi_ do fator de um fluxo do ativo x que fixa em T. Um extinguisher já traz o da sua referência.
    std::uint32_t phi_index(std::size_t n, const Role& role, const GenericTrade& t, std::size_t x, double T, std::optional<double> reset = {}, bool nobody = false) {
        const World& w = worlds_[n];
        const auto& refs = refs_[w.book];
        std::vector<double> v(nodes_.size(), 1.0);
        bool any = false;
        for (std::size_t r = 0; r < refs.size(); ++r) {
            const auto& q = refs[r].x;
            if (!q.fx_jump.on() || !follows(mkt_.scalars[x].name, q.fx_jump.scalar) || (t.extinguisher && t.extinguisher->name == q.name)) continue;
            any = true;
            const StepCurve common = common_shock(book_[w.book].hazard, q);
            const char state = nobody ? char(0) : role.before && w.state[r] == 1 ? char(0) : w.state[r];
            for (std::uint32_t i = 0; i < nodes_.size(); ++i) {
                v[i] *= jump_factor(refs[r], common, state, node_time(i), T);
                if (reset) v[i] /= jump_factor(refs[r], common, state, node_time(i), *reset);
            }
        }
        if (!any) return kNone;
        const auto [it, fresh] = phi_at_.emplace(v, static_cast<std::uint32_t>(phi_.size()));
        if (fresh) phi_.insert(phi_.end(), v.begin(), v.end());
        return it->second;
    }
    // V(phi S; K) = phi V(S; K / phi): o fluxo de sempre, com outra quantidade e outro strike
    const Flow& at_node(const Flow& f, std::size_t i, Flow& tmp) const {
        if (f.phi == kNone) return f;
        const double p = phi_[f.phi + i];
        tmp = f;
        if (f.kind == FlowKind::Ratio && f.rfx == RatioFx::Outside) {  // o strike já está fora do câmbio
            tmp.a *= p;
            return tmp;
        }
        if (f.kind == FlowKind::Daily) {  // o strike é em US$: só o que já fixou, em R$, não salta
            tmp.a *= p, tmp.known /= p;
            return tmp;
        }
        tmp.a *= p, tmp.strike /= p, tmp.known /= p, tmp.level /= p;  // a barreira também vê o salto daqui para a frente
        return tmp;
    }
    const FloatFlow& at_node(const FloatFlow& f, std::size_t i, FloatFlow& tmp) const {
        if (f.phi == kNone) return f;
        tmp = f;
        tmp.a *= phi_[f.phi + i], tmp.b *= phi_[f.phi + i];
        return tmp;
    }
    // O ativo salta quando `fx` salta?
    bool follows(const std::string& scalar, const std::string& fx) const {
        return scalar == fx || (!scalar.empty() && mkt_.scalars[mkt_.scalar(scalar)].jumps_with == fx);
    }
    bool touches(const GenericTrade& t, const std::string& scalar) const {
        return std::any_of(t.flows.begin(), t.flows.end(), [&](const auto& f) { return follows(f.scalar, scalar) && (f.per.empty() || f.ratio_fx != RatioFx::Fixed); }) ||
               std::any_of(t.floats.begin(), t.floats.end(), [&](const auto& l) { return l.scalar == scalar; });
    }

    void make_worlds() {
        const std::size_t S = book_.size();
        refs_.resize(S);
        std::vector<GenericNettingSet> extra;
        std::vector<World> extra_worlds;
        std::vector<std::vector<Role>> extra_roles;
        for (std::size_t s = 0; s < S; ++s) {
            const auto& ns = book_[s];
            if (ns.trades.empty()) throw std::invalid_argument("Netting set " + ns.id + ": sem trades");
            auto& refs = refs_[s];
            std::map<std::string, std::size_t> at;
            auto check_jump = [&](const FxJump& j, const std::string& who) {
                if (!j.on()) return;
                if (cfg_.funding == FundingScope::Portfolio) throw std::invalid_argument(who + ": salto do cambio pede FundingScope::NettingSet");
                if (!(j.size > -1.0 && j.size <= 10.0) || !mkt_.scalars[mkt_.scalar(j.scalar)].drift.rate_differential)
                    throw std::invalid_argument(who + ": salto do cambio pede tamanho acima de -100% e um ativo com RateDifferential");
            };
            check_jump(ns.fx_jump, "Netting set " + ns.id);
            if (ns.fx_jump.on()) {  // a contraparte é uma referência mesmo sem extinguisher
                Extinguisher x;
                x.hazard = ns.hazard, x.joint = 1.0, x.lgd = ns.lgd, x.fx_jump = ns.fx_jump;
                at.emplace("", 0), refs.push_back({x, true});
            }
            auto note = [&](Extinguisher x, const std::string& who, bool margin) {
                auto bad = [&](const std::string& m) { return std::invalid_argument(who + ": extinguisher " + m); };
                if (cfg_.funding == FundingScope::Portfolio) throw bad("pede FundingScope::NettingSet");
                if (x.own() && x.fx_jump.on()) throw bad("do cliente com salto proprio: o salto fica no netting set");
                if (x.own()) x.hazard = ns.hazard, x.joint = 1.0, x.lgd = ns.lgd, x.fx_jump = ns.fx_jump;
                check_jump(x.fx_jump, who);
                if (x.hazard.values.empty() || x.hazard.values.size() != x.hazard.edges.size() + 1) throw bad("sem a hazard da referencia " + x.name);
                if (std::any_of(x.hazard.values.begin(), x.hazard.values.end(), [](double h) { return !(h >= 0.0); })) throw bad("com hazard negativa");
                if (!(x.joint >= 0.0 && x.joint <= 1.0 && x.recovery >= 0.0 && x.recovery <= 1.0)) throw bad("com joint ou recovery fora de 0 a 1");
                const auto [it, fresh] = at.emplace(x.name, refs.size());
                if (fresh) refs.push_back({x, false});
                Reference& r = refs[it->second];
                if (r.x.joint != x.joint || !(r.x.fx_jump == x.fx_jump) || r.x.hazard.edges != x.hazard.edges || r.x.hazard.values != x.hazard.values)
                    throw bad("com a referencia " + x.name + " definida de dois jeitos no netting set");
                r.joint_world = r.joint_world || (x.joint > 0.0 && (x.recovery > 0.0 || x.fx_jump.on() || margin));
            };
            for (const auto& x : ns.references) note(x, "Netting set " + ns.id, ns.csa.has_value());
            for (const auto& t : ns.trades)
                if (t.extinguisher) note(*t.extinguisher, "Trade " + t.id, ns.csa || t.csa);
            for (const auto& t : ns.trades) {
                if (!t.reference) continue;
                const auto& q = *t.reference;
                auto bad = [&](const std::string& m) { return std::invalid_argument("Trade " + t.id + ": referencia de credito " + m); };
                if (cfg_.funding == FundingScope::Portfolio) throw bad("pede FundingScope::NettingSet");
                if (t.extinguisher) throw bad("nao combina com extinguisher");
                const auto& cv = mkt_.curves[mkt_.curve(q.curve)];
                if (cv.credit_of.empty() || cv.derived()) throw bad("pede uma curva de hazard: " + q.curve);
                if (!(q.joint >= 0.0 && q.joint <= 1.0)) throw bad("com joint fora de 0 a 1");
                Extinguisher x;
                x.name = "CDS:" + q.curve, x.joint = q.joint;
                for (std::size_t j = 0; j < cv.f0.size(); ++j) {  // a de hoje: só limita o choque comum
                    if (j) x.hazard.edges.push_back(j / 12.0);
                    x.hazard.values.push_back(cv.f0[j]);
                }
                const auto [it, fresh] = at.emplace(x.name, refs.size());
                if (fresh) refs.push_back({x, q.joint > 0.0, q.curve});
                if (refs[it->second].x.joint != q.joint) throw bad(q.curve + " com dois valores de joint no netting set");
            }
            if (refs.size() > 3) throw std::invalid_argument("Netting set " + ns.id + ": no maximo 3 referencias de credito");
            std::size_t n = 1;
            for (std::size_t k = 0; k < refs.size(); ++k) n *= 3;
            for (std::size_t c = 0; c < n; ++c) {
                World w;
                w.book = s;
                bool use = true;
                for (std::size_t k = 0, q = c; k < refs.size(); ++k, q /= 3) {
                    w.state.push_back(static_cast<char>(q % 3));
                    use = use && (q % 3 != 1 || refs[k].joint_world);
                    use = use && !(q % 3 == 2 && refs[k].x.own() && refs[k].joint_world);  // peso zero
                }
                if (!use) continue;
                GenericNettingSet out = ns;
                out.trades.clear();
                std::vector<Role> roles;
                auto jumps_now = [&](const GenericTrade& t) {  // o câmbio dele salta junto com o default do cliente
                    for (std::size_t k = 0; k < refs.size(); ++k)
                        if (w.state[k] == 1 && refs[k].x.fx_jump.on() && touches(t, refs[k].x.fx_jump.scalar)) return true;
                    return false;
                };
                for (const auto& t : ns.trades) {
                    const char st = t.reference ? w.state[at.at("CDS:" + t.reference->curve)] : t.extinguisher ? w.state[at.at(t.extinguisher->name)] : char(0);
                    if (st == 2) continue;
                    if (st == 1 && t.reference) {  // colateral de antes do default, exposição de depois: a proteção vence na hora
                        if (ns.csa || t.csa) roles.push_back({0.0, true, true}), out.trades.push_back(t);
                        GenericTrade due;
                        due.id = t.id;
                        GenericFlow f;
                        f.curve = mkt_.numeraire, f.amount = t.reference->payoff, f.scalar = t.reference->scalar, f.cash = true;
                        for (const auto& q : t.flows) f.t_pay = std::max(f.t_pay, q.t_pay);
                        due.flows.push_back(std::move(f));
                        roles.push_back({1.0, false, false}), out.trades.push_back(std::move(due));
                        continue;
                    }
                    GenericTrade x = t.extinguisher ? surviving(t, refs[at.at(t.extinguisher->name)].x) : t;
                    if (st == 1) {  // a recovery é sobre o valor de antes
                        roles.push_back({t.extinguisher->recovery, true, true});
                    } else if (jumps_now(t) && (ns.csa || t.csa)) {  // colateral de antes do salto, exposição de depois
                        roles.push_back({0.0, true, true});
                        out.trades.push_back(x);
                        roles.push_back({1.0, false, false});
                    } else {
                        roles.push_back({});
                    }
                    out.trades.push_back(std::move(x));
                }
                if (out.trades.empty()) continue;  // nada vale nada neste mundo
                if (c == 0) {
                    sets_.push_back(std::move(out)), worlds_.push_back(std::move(w)), roles_.push_back(std::move(roles));
                } else {
                    for (const char st : w.state)
                        if (st == 2) out.balance.reset();  // o saldo de hoje é o do mundo em que todas vivem
                    extra.push_back(std::move(out)), extra_worlds.push_back(std::move(w)), extra_roles.push_back(std::move(roles));
                }
            }
        }
        // os S primeiros são os netting sets como estão hoje; os outros vêm depois
        for (std::size_t k = 0; k < extra.size(); ++k)
            sets_.push_back(std::move(extra[k])), worlds_.push_back(std::move(extra_worlds[k])), roles_.push_back(std::move(extra_roles[k]));
    }
    // Cada fluxo vezes a sobrevivência até o pagamento. Os períodos se separam porque a perna CDI só telescopa sem ela.
    // Com salto do câmbio, o trade só paga se ele ainda não veio: o forward em T é o de mercado vezes exp(-J H(T)).
    GenericTrade surviving(const GenericTrade& t, const Extinguisher& ref) const {
        StepCurve h = ref.hazard;
        auto A = [&](double u) { return ref.fx_jump.on() ? std::exp(-ref.fx_jump.size * ref.hazard.integral(std::max(u, 0.0))) : 1.0; };
        auto quanto = [&](GenericFlow& f) {
            if (!ref.fx_jump.on() || !follows(f.scalar, ref.fx_jump.scalar)) return;
            if (f.ratio_fx == RatioFx::Daily && !f.per.empty()) {  // cada dia com o X dele
                for (auto& q : f.average)
                    if (q.t > 0.0) q.weight *= A(q.t);
                return;
            }
            if (!f.per.empty()) {  // c não salta: só o X que converte
                const double a = A(f.average.empty() ? f.t_fix.value_or(f.t_pay) : f.average.back().t);
                if (f.ratio_fx != RatioFx::Fixed) f.amount *= a;
                if (f.ratio_fx == RatioFx::Inside) f.strike /= a;
                return;
            }
            const double a = A(f.t_fix.value_or(f.t_pay));
            if (!f.average.empty()) {
                for (auto& q : f.average) {
                    if (q.t > 0.0) q.weight *= A(q.t);
                    if (f.floating_strike) q.weight /= a;
                }
                if (f.floating_strike) f.amount *= a;
            } else if (f.t_reset || f.reset_fixing) {
                f.amount *= a / A(f.t_reset.value_or(0.0));
            } else {
                f.amount *= a;
                if (f.option) f.strike /= a;
            }
        };
        for (double& v : h.values) v *= 1.0 - t.extinguisher->recovery;
        GenericTrade o;
        o.id = t.id, o.csa = t.csa, o.extinguisher = t.extinguisher;
        o.extinguisher->hazard = h;  // já líquida da recovery
        split_periods(t, mkt_.numeraire, [&](GenericTrade x, const std::string&, double T, double) {
            const double q = std::exp(-h.integral(std::max(T, 0.0)));
            for (auto& f : x.flows) quanto(f), f.amount *= q, o.flows.push_back(std::move(f));
            for (auto& l : x.cdi) l.notional *= q, o.cdi.push_back(std::move(l));
            for (auto& l : x.floats) l.notional *= q * (l.scalar == ref.fx_jump.scalar && !l.scalar.empty() ? A(T) : 1.0), o.floats.push_back(std::move(l));
        });
        return o;
    }
    void compile_worlds() {
        const std::size_t E = t_.size() - 1, N = sets_.size();
        for (std::size_t n = 0; n < N; ++n) {
            World& w = worlds_[n];
            const auto& refs = refs_[w.book];
            w.cva.assign(E, 1.0), w.other.assign(E, 1.0);
            for (std::size_t r = 0; r < refs.size(); ++r) {
                const StepCurve &hc = book_[w.book].hazard, &hr = refs[r].x.hazard, both = common_shock(hc, refs[r].x);
                const bool path = !refs[r].curve.empty();
                if (path) {
                    const std::size_t c = mkt_.curve(refs[r].curve);
                    typename World::Path p{proj_of(c), static_cast<std::uint32_t>(c), w.state[r] == 2, {}};
                    for (std::size_t e = 0; e < E; ++e) p.common.push_back(both.integral(t_[e]));
                    w.paths.push_back(std::move(p));
                }
                for (std::size_t e = 0; e < E; ++e) {
                    const double q = path && w.state[r] == 2 ? 0.0 : path ? 1.0 : std::exp(both.integral(t_[e]) - hr.integral(t_[e])), dc = hc.integral(t_[e + 1]) - hc.integral(t_[e]);
                    const double k = dc > 0.0 ? std::clamp((both.integral(t_[e + 1]) - both.integral(t_[e])) / dc, 0.0, 1.0) : 0.0;
                    // sem mundo próprio, quebrar junto é o mesmo que já ter quebrado
                    const double joint = q * k;
                    w.cva[e] *= w.state[r] == 0 ? q - joint : w.state[r] == 1 ? joint : 1.0 - q + (refs[r].joint_world ? 0.0 : joint);
                    w.other[e] *= w.state[r] == 0 ? q : w.state[r] == 1 ? 0.0 : 1.0 - q;
                }
            }
            for (std::size_t e = 0; e < E && !refs.empty(); ++e) {
                const std::size_t i = e * N + n;
                wt_.cva[i] *= w.cva[e];
                for (auto* v : {&wt_.dva, &wt_.rec, &wt_.post, &wt_.borrow, &wt_.lend}) (*v)[i] *= w.other[e];
            }
        }
    }

    void validate_market() {
        if (cfg_.n_paths == 0 || cfg_.batch == 0) throw std::invalid_argument("GenericConfig: n_paths e batch > 0");
        if (!(cfg_.mta_smooth >= 0.0 && cfg_.mta_smooth <= 1.0))
            throw std::invalid_argument("GenericConfig: mta_smooth entre 0 e 1");
        if (cfg_.antithetic && cfg_.n_paths % 2) throw std::invalid_argument("GenericConfig: antithetic pede n_paths par");
        for (std::size_t s : cfg_.trace)
            if (s >= cfg_.n_paths) throw std::invalid_argument("GenericConfig: trace alem de n_paths");
        if (sets_.empty()) throw std::invalid_argument("GenericEngine: sem netting sets");
        auto step_curve = [](const StepCurve& c, const char* what) {
            if (c.values.size() != c.edges.size() + 1)
                throw std::invalid_argument(std::string(what) + ": values precisa ter um elemento a mais que edges");
        };
        for (const auto& s : sets_) step_curve(s.hazard, "hazard da contraparte");
        step_curve(cfg_.own.hazard, "hazard proprio");
        step_curve(fund_.borrow, "borrow");
        step_curve(fund_.lend, "lend");
        step_curve(cfg_.col_spread_rec, "col_spread_rec");
        step_curve(cfg_.col_spread_post, "col_spread_post");
        std::set<std::string> names;
        for (const auto& c : mkt_.curves) {
            if (!names.insert(c.name).second) throw std::invalid_argument("GenericMarket: nome repetido " + c.name);
            if (c.derived()) {
                if (mkt_.curves[mkt_.curve(c.base_curve)].derived())
                    throw std::invalid_argument("Curva " + c.name + ": a base nao pode ser derivada");
                continue;
            }
            if (std::fabs(c.h * kDaysPerYear - kDaysPerBucket) > 1e-9)
                throw std::invalid_argument("Curva " + c.name + ": so h = 1/12 (21 dias uteis)");
            if (c.vol.empty()) throw std::invalid_argument("Curva " + c.name + ": sem fatores de vol");
            for (const auto& row : c.vol)
                if (row.size() < c.f0.size()) throw std::invalid_argument("Curva " + c.name + ": vol com poucos tenors");
            if (c.drift == CurveDrift::Provided && c.mu.size() < c.f0.size())
                throw std::invalid_argument("Curva " + c.name + ": drift fornecido com poucos tenors");
        }
        for (const auto& x : mkt_.scalars) {
            if (!names.insert(x.name).second) throw std::invalid_argument("GenericMarket: nome repetido " + x.name);
            if (!(x.S0 > 0.0) || x.vol < 0.0) throw std::invalid_argument("Ativo " + x.name + ": S0 > 0 e vol >= 0");
            if (const auto& q = x.vol_shape; !q.values.empty() || !q.edges.empty()) {
                step_curve(q, ("Ativo " + x.name + ": vol_shape").c_str());
                double a = 0.0;
                for (double e : q.edges) {
                    if (!(e > a) || std::fabs(12.0 * e - std::round(12.0 * e)) > 1e-6) throw std::invalid_argument("Ativo " + x.name + ": as faixas de vol mudam em meses inteiros, em ordem");
                    a = e;
                }
                for (double v : q.values)
                    if (!(v >= 0.0)) throw std::invalid_argument("Ativo " + x.name + ": vol negativa numa faixa");
            }
        }
        if (const auto* p = mkt_.pricing.get()) {
            auto same = [](const auto& a, const auto& b) { return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) { return x.name == y.name; }); };
            if (!same(p->curves, mkt_.curves) || !same(p->scalars, mkt_.scalars)) throw std::invalid_argument("GenericMarket: o mercado de apreco tem outras curvas ou ativos");
            for (const auto& c : p->curves)
                for (const auto& row : c.vol)
                    if (row.size() < c.f0.size()) throw std::invalid_argument("Curva " + c.name + ": vol de apreco com poucos tenors");
        }
        if (mkt_.curves[mkt_.curve(mkt_.numeraire)].derived())
            throw std::invalid_argument("GenericMarket: o numerario precisa ser curva-base");
        // quanto: sem ele, S P_for / B deixa de ser martingal
        std::set<std::string> explicit_quanto;
        for (const auto& c : mkt_.curves)
            if (!c.quanto_spot.empty()) explicit_quanto.insert(c.name);
        for (const auto& x : mkt_.scalars) {
            if (!x.drift.rate_differential) continue;
            auto& fc = mkt_.curves[mkt_.base_of(mkt_.curve(x.drift.foreign))];
            if (&fc == &mkt_.curves[mkt_.base_of(mkt_.curve(x.drift.dom))] || fc.drift == CurveDrift::Provided) continue;
            if (fc.quanto_spot.empty())
                fc.quanto_spot = x.name;
            else if (fc.quanto_spot != x.name && !explicit_quanto.count(fc.name))
                throw std::invalid_argument("Curva " + fc.name + ": estrangeira de dois cambios (" + fc.quanto_spot +
                                            ", " + x.name + "); informe quanto_spot");
        }
    }

    // A hazard de um CDS em dólar está na medida do dólar, como os juros dele: leva o mesmo ajuste quanto
    void validate_credit() {
        for (auto& c : mkt_.curves) {
            if (c.credit_of.empty()) continue;
            const auto& r = mkt_.curves[mkt_.base_of(mkt_.curve(c.credit_of))];
            if (c.derived() || !r.credit_of.empty() || &r == &c) throw std::invalid_argument("Curva de hazard " + c.name + ": credit_of e a curva de juros da moeda");
            if (c.drift != CurveDrift::Discrete) throw std::invalid_argument("Curva de hazard " + c.name + ": so com drift calculado");
            c.quanto_spot = r.quanto_spot;
        }
    }
    static int to_day(double t, const std::string& what) {
        const double d = t * kDaysPerYear;
        const int i = static_cast<int>(std::lround(d));
        if (std::fabs(d - i) > 1e-6) throw std::invalid_argument(what + ": data fora da contagem de dias uteis/252");
        return i;
    }

    void compile_dates_and_groups() {
        int last = 0;
        for (const auto& ns : sets_) {
            for (const auto& t : ns.trades) {
                int m = 0;
                for (const auto& f : t.flows) m = std::max(m, to_day(f.t_pay, t.id));
                for (const auto& l : t.cdi)
                    for (double d : l.pay_dates) m = std::max(m, to_day(d, t.id));
                for (const auto& l : t.floats)
                    for (double d : l.pay_dates) m = std::max(m, to_day(d, t.id));
                if (m <= 0) throw std::invalid_argument("Trade " + t.id + ": vencido");
                last = std::max(last, m);
            }
        }
        last = (last + kDaysPerBucket - 1) / kDaysPerBucket * kDaysPerBucket;
        const int step = cfg_.grid == GridKind::Daily ? 1 : kDaysPerBucket;
        std::set<int> days, expo;
        for (int d = 0; d <= last; d += step) {
            days.insert(d);
            if (d < last) expo.insert(d);
        }
        // grupos de colateral: as mesmas regras de netting.hpp
        for (std::size_t n = 0, k = 0; n < sets_.size(); ++n) {
            const auto& ns = sets_[n];
            std::map<std::string, std::size_t> keys;
            for (std::size_t q = 0; q < ns.trades.size(); ++q) {
                const auto& t = ns.trades[q];
                const std::uint32_t kt = static_cast<std::uint32_t>(k++);
                trade_group_.push_back(kNone);
                if (!roles_[n][q].margin) continue;
                const Csa* c = t.csa ? &*t.csa : (ns.csa ? &*ns.csa : nullptr);
                if (!c) continue;
                const std::string key = !c->id.empty() ? c->id : (t.csa ? "trade:" + t.id : "ns:" + ns.id);
                const auto [it, fresh] = keys.emplace(key, groups_.size());
                if (fresh) {
                    c->validate();
                    if (c->margin_frequency_days < 1) throw std::invalid_argument("Csa: frequencia >= 1 dia");
                    Group g;
                    g.csa = *c;
                    g.name = ns.id + "/" + key;
                    g.ns = static_cast<std::uint32_t>(n);
                    if (!t.csa) g.balance = ns.balance;
                    groups_.push_back(std::move(g));
                    for (int d : expo)
                        if (d >= c->mpor_days) days.insert(d - c->mpor_days);
                } else if (!groups_[it->second].csa.same_terms(*c)) {
                    throw std::invalid_argument("Netting set " + ns.id + ": CSA '" + key + "' com termos diferentes");
                }
                groups_[it->second].trades.push_back(kt);
                trade_group_.back() = static_cast<std::uint32_t>(it->second);
            }
        }
        for (const auto& ns : sets_)  // o dia da PTAX final
            for (const auto& t : ns.trades)
                for (const auto& f : t.flows)
                    if (!f.per.empty() && !f.average.empty())
                        if (const int d = to_day(f.average.back().t, t.id); d > 0 && d <= last) days.insert(d);
        if (cfg_.event_nodes)
            for (const auto& ns : sets_)
                for (const auto& t : ns.trades) {
                    auto add = [&](double x) {
                        if (const int d = to_day(x, t.id); d > 0 && d <= last) days.insert(d);
                    };
                    for (const auto& f : t.flows) {
                        add(f.t_pay);
                        if (f.t_fix) add(*f.t_fix);
                        if (f.t_reset) add(*f.t_reset);
                        if (!f.credit.empty()) add(f.t_alive);
                    }
                    for (const auto& l : t.cdi) {
                        add(l.start);
                        for (double d : l.pay_dates) add(d);
                    }
                    for (const auto& l : t.floats) {
                        const double lag = tenor_months(l.tenor) ? l.fixing_lag / double(kDaysPerYear) : 0.0;
                        double S = l.start;
                        for (double d : l.pay_dates) {
                            add(S), add(S - lag), add(d);
                            S = d;
                        }
                    }
                }
        nodes_.assign(days.begin(), days.end());
        node_of_day_.assign(static_cast<std::size_t>(last) + 1, kNone);
        for (std::size_t i = 0; i < nodes_.size(); ++i) node_of_day_[nodes_[i]] = static_cast<std::uint32_t>(i);
        expo_of_node_.assign(nodes_.size(), kNone);
        for (int d : expo) {
            expo_of_node_[node_of_day_[d]] = static_cast<std::uint32_t>(expo_.size());
            expo_.push_back(node_of_day_[d]);
        }
        n_pfe_ = static_cast<std::size_t>(last / kDaysPerBucket);
        Mact_ = n_pfe_;
        ring_ = 1;
        for (auto& g : groups_) {
            g.used_by.assign(nodes_.size(), kNone);
            for (std::size_t e = 0; e < expo_.size(); ++e) {
                const int d = nodes_[expo_[e]] - g.csa.mpor_days;
                const std::uint32_t ln = d >= 0 ? node_of_day_[d] : kNone;
                g.lag.push_back(ln);
                g.can_call.push_back(cfg_.grid == GridKind::Monthly || (d >= 0 && d % g.csa.margin_frequency_days == 0));
                if (ln == kNone) continue;
                g.used_by[ln] = static_cast<std::uint32_t>(e);
                ring_ = std::max<std::size_t>(ring_, expo_[e] - ln + 1);
            }
        }
    }

    void compile_factors() {
        const std::size_t C = mkt_.curves.size(), X = mkt_.scalars.size();
        curve_on_.assign(C, false);
        scalar_on_.assign(X, false);
        dom_.assign(X, 0);
        for_.assign(X, 0);
        for (std::size_t x = 0; x < X; ++x)
            if (mkt_.scalars[x].drift.rate_differential) {
                dom_[x] = mkt_.curve(mkt_.scalars[x].drift.dom);
                for_[x] = mkt_.curve(mkt_.scalars[x].drift.foreign);
            }
        num_ = mkt_.curve(mkt_.numeraire);
        curve_on_[num_] = true;
        auto use_curve = [&](const std::string& n) {
            const std::size_t c = mkt_.curve(n);
            curve_on_[c] = curve_on_[mkt_.base_of(c)] = true;
        };
        for (const auto& ns : sets_)
            for (const auto& t : ns.trades)
                for (const auto& l : t.floats) {
                    use_curve(l.curve);
                    if (l.scalar.empty()) continue;
                    const std::size_t x = mkt_.scalar(l.scalar);
                    scalar_on_[x] = true;
                    if (!mkt_.scalars[x].drift.rate_differential || mkt_.curve(mkt_.scalars[x].drift.dom) != num_)
                        throw std::invalid_argument("Trade " + t.id + ": perna flutuante pede cambio com RateDifferential contra o numerario");
                    use_curve(mkt_.scalars[x].drift.foreign);
                }
        for (const auto& ns : sets_)
            for (const auto& t : ns.trades)
                for (const auto& f : t.flows) {
                    use_curve(f.curve);
                    if (!f.credit.empty()) {
                        const std::size_t c = mkt_.curve(f.credit);
                        use_curve(f.credit), use_curve(mkt_.curves[c].credit_of);
                        proj_of(c);
                    }
                    if (f.scalar.empty()) continue;
                    if (!f.per.empty()) {
                        const std::size_t y = mkt_.scalar(f.per);
                        scalar_on_[y] = true;
                        use_curve(mkt_.scalars[y].drift.foreign);
                    }
                    const std::size_t x = mkt_.scalar(f.scalar);
                    scalar_on_[x] = true;
                    if (mkt_.scalars[x].drift.rate_differential) {
                        use_curve(mkt_.scalars[x].drift.dom);
                        use_curve(mkt_.scalars[x].drift.foreign);
                    }
                }
        for (std::size_t c = 0; c < C; ++c)
            if (curve_on_[c] && mkt_.curves[c].tenors() < Mact_)
                throw std::invalid_argument("Curva " + mkt_.curves[c].name + ": menos tenors que o horizonte dos trades");

        // fatores ativos primeiro; os demais só entram com full_correlation
        fac_curve_.assign(C, 0);
        fac_scalar_.assign(X, 0);
        for (bool active : {true, false}) {
            if (!active && !cfg_.full_correlation) break;
            for (std::size_t c = 0; c < C; ++c) {
                if (mkt_.curves[c].derived() || curve_on_[c] != active) continue;
                fac_curve_[c] = factors_.size();
                for (std::size_t k = 0; k < mkt_.curves[c].vol.size(); ++k)
                    factors_.push_back(mkt_.curves[c].factor_name(k));
            }
            for (std::size_t x = 0; x < X; ++x)
                if (scalar_on_[x] == active) {
                    fac_scalar_[x] = factors_.size();
                    factors_.push_back(mkt_.scalars[x].name);
                }
            if (active) n_active_ = factors_.size();
        }
        n_draw_ = factors_.size();
        L_ = mkt_.corr.cholesky(factors_);
        if (cfg_.stable_draws) {
            // draw() já entrega os choques correlacionados, na ordem do mercado: aqui L = identidade.
            // Um fator novo no FIM do mercado não muda os anteriores (a Cholesky é triangular).
            // Fator de vol zero (moeda sem curva própria) vai para o fim: assim, somar uma moeda ao mercado não muda as outras.
            // Pela mesma razão, as hazards de CDS vêm depois de tudo.
            std::vector<std::string> all, still, credit;
            for (const auto& c : mkt_.curves)
                for (std::size_t k = 0; !c.derived() && k < c.vol.size(); ++k) {
                    if (!c.credit_of.empty()) {
                        credit.push_back(c.factor_name(k));
                        continue;
                    }
                    const bool moves = std::any_of(c.vol[k].begin(), c.vol[k].end(), [](double v) { return v != 0.0; });
                    (moves ? all : still).push_back(c.factor_name(k));
                }
            for (const auto& x : mkt_.scalars) all.push_back(x.name);
            all.insert(all.end(), still.begin(), still.end());
            all.insert(all.end(), credit.begin(), credit.end());
            Lall_ = mkt_.corr.cholesky(all);
            n_all_ = all.size();
            for (const auto& f : factors_)
                in_all_.push_back(static_cast<std::size_t>(std::find(all.begin(), all.end(), f) - all.begin()));
            for (std::size_t a = 0; a < n_draw_; ++a)
                for (std::size_t b = 0; b < n_draw_; ++b) L_[a * n_draw_ + b] = a == b ? 1.0 : 0.0;
        }

        // vol dos ativos: faixa de cada passo e variância acumulada por dia
        sig_begin_.assign(X, 0);
        seg_at_.assign(X * nodes_.size(), 0);
        seg_end_.clear(), sg_.clear(), wvar_.assign(X, {});
        for (std::size_t x = 0; x < X; ++x) {
            const auto& sc = mkt_.scalars[x];
            sig_begin_[x] = sg_.size();
            for (std::size_t b = 0; b < sc.vol_steps(); ++b) {
                sg_.push_back(sc.sigma(b));
                seg_end_.push_back(b < sc.vol_shape.edges.size() ? static_cast<int>(std::lround(12.0 * sc.vol_shape.edges[b])) * kDaysPerBucket : std::numeric_limits<int>::max());
            }
            std::size_t b = 0;
            for (std::size_t i = 0; i < nodes_.size(); ++i) {
                while (nodes_[i] >= seg_end_[sig_begin_[x] + b]) ++b;
                seg_at_[x * nodes_.size() + i] = static_cast<std::uint32_t>(b);
            }
            if (sc.vol_steps() == 1) continue;
            b = 0;
            wvar_[x].assign(1, 0.0);
            for (int d = 0; d < nodes_.back(); ++d) {
                while (d >= seg_end_[sig_begin_[x] + b]) ++b;
                wvar_[x].push_back(wvar_[x].back() + sc.sigma(b) * sc.sigma(b) / kDaysPerYear);
            }
        }

        // variância de apreço, se for outra
        price_var_.clear();
        if (mkt_.pricing)
            for (const auto& sc : mkt_.pricing->scalars) {
                PriceVar& v = price_var_.emplace_back();
                v.flat = sc.sigma(0) * sc.sigma(0);
                if (sc.vol_steps() == 1) continue;
                v.sum.assign(1, 0.0);
                for (int d = 0; d < nodes_.back(); ++d) {
                    const double g = sc.sigma(sc.vol_shape.bucket(d / double(kDaysPerYear)));
                    v.sum.push_back(v.sum.back() + g * g / kDaysPerYear);
                }
            }

        // drifts (não dependem de f0: a compilação serve para qualquer estado inicial)
        mu_.resize(C);
        const VolState vol = vols();
        vol_begin_.assign(C, 0);
        n_vol_ = 0;
        for (std::size_t c = 0; c < C; ++c) {
            const auto& cv = mkt_.curves[c];
            if (!curve_on_[c] || cv.derived()) continue;
            if (cv.drift == CurveDrift::Provided) {
                mu_[c] = cv.mu;
                continue;
            }
            mu_[c] = drift_of<double>(c, vol);
        }
        mu_begin_.assign(C, 0);
        n_mu_ = 0;
        for (std::size_t c = 0; c < C; ++c) {
            mu_begin_[c] = n_mu_, n_mu_ += mu_steps(c) * Mact_;
            vol_begin_[c] = n_vol_;
            if (curve_on_[c]) n_vol_ += mkt_.curves[c].vol.size() * Mact_;
        }
    }

    // Conta que capitaliza a curva c, e a posição dela em proj_
    std::uint32_t proj_of(std::size_t c) {
        const auto it = std::find(proj_.begin(), proj_.end(), c);
        const auto at = static_cast<std::uint32_t>(it - proj_.begin());
        if (it == proj_.end()) proj_.push_back(c);
        return at;
    }
    double step_sigma(std::size_t x, std::size_t i) const { return sg_[sig_begin_[x] + seg_at_[x * nodes_.size() + i]]; }
    std::vector<double> own_correlation(std::size_t c) const {
        std::vector<std::string> own;
        for (std::size_t k = 0; k < mkt_.curves[c].vol.size(); ++k) own.push_back(mkt_.curves[c].factor_name(k));
        return mkt_.corr.submatrix(own);
    }
    // ---- vol do ativo, por faixa ------------------------------------------------
    // f(faixa, anos) para cada pedaço dos dias (d0, d1]
    template <class F>
    void vol_pieces(std::size_t x, int d0, int d1, F&& f) const {
        const std::size_t n = mkt_.scalars[x].vol_steps();
        for (std::size_t b = 0; b < n && d0 < d1; ++b) {
            const int e = std::min(seg_end_[sig_begin_[x] + b], d1);
            if (e > d0) f(b, (e - d0) / double(kDaysPerYear)), d0 = e;
        }
    }
    double variance(std::size_t x, int d0, int d1) const {
        if (wvar_[x].empty()) return sg_[sig_begin_[x]] * sg_[sig_begin_[x]] * ((d1 - d0) / double(kDaysPerYear));
        return wvar_[x][static_cast<std::size_t>(d1)] - wvar_[x][static_cast<std::size_t>(d0)];
    }
    // A mesma conta com a vol que apreça: só difere de variance() com GenericMarket::pricing
    double price_variance(std::size_t x, int d0, int d1) const {
        if (price_var_.empty()) return variance(x, d0, d1);
        const PriceVar& v = price_var_[x];
        return v.sum.empty() ? v.flat * ((d1 - d0) / double(kDaysPerYear)) : v.sum[static_cast<std::size_t>(d1)] - v.sum[static_cast<std::size_t>(d0)];
    }
    bool flat_price_vol(std::size_t x) const { return price_var_.empty() ? wvar_[x].empty() : price_var_[x].sum.empty(); }
    template <class T>
    T variance(const std::vector<T>& sigma, std::size_t x, int d0, int d1) const {
        T v(0.0);
        vol_pieces(x, d0, d1, [&](std::size_t b, double tau) { v += sigma[b] * sigma[b] * tau; });
        return v;
    }
    // O ajuste quanto usa a vol do câmbio, então o drift da curva estrangeira muda com a faixa dela
    std::size_t mu_steps(std::size_t c) const {
        const auto& cv = mkt_.curves[c];
        return cv.quanto_spot.empty() || cv.derived() || cv.drift == CurveDrift::Provided ? 1 : mkt_.scalars[mkt_.scalar(cv.quanto_spot)].vol_steps();
    }
    std::size_t mu_offset(std::size_t c, std::size_t i) const {  // do passo i, dentro do drift da curva c
        return mu_steps(c) == 1 ? 0 : seg_at_[mkt_.scalar(mkt_.curves[c].quanto_spot) * nodes_.size() + i] * Mact_;
    }

    // Drift discreto da curva c, [faixa][tenor]. T = aad::Number na fita com vega.
    template <class T>
    std::vector<T> drift_of(std::size_t c, const VolSet<T>& vs) const {
        const auto& cv = mkt_.curves[c];
        const auto& vol = vs.curve[c];
        const std::size_t K = cv.vol.size();
        const std::vector<double> R = own_correlation(c);
        const std::size_t B = mu_steps(c);
        std::vector<T> q(B * K, T(0.0)), S(K, T(0.0)), quanto(B);
        if (!cv.quanto_spot.empty()) {
            const std::size_t x = mkt_.scalar(cv.quanto_spot);
            for (std::size_t b = 0; b < B; ++b)
                for (std::size_t k = 0; k < K; ++k) q[b * K + k] = vs.sigma[x][b] * mkt_.corr.rho(cv.factor_name(k), cv.quanto_spot);
        }
        std::vector<T> mu(B * Mact_, T(0.0));
        T prev(0.0);
        // curva de hazard: |S_juros + S_hazard|^2 - |S_juros|^2 = |S_hazard|^2 + 2 S_juros . S_hazard
        const std::size_t r = cv.credit_of.empty() ? c : mkt_.base_of(mkt_.curve(cv.credit_of)), Kr = r == c ? 0 : mkt_.curves[r].vol.size();
        std::vector<T> Sr(Kr, T(0.0));
        for (std::size_t d = 1; d < Mact_; ++d) {
            T quad(0.0);
            std::fill(quanto.begin(), quanto.end(), T(0.0));
            for (std::size_t k = 0; k < K; ++k) {
                S[k] += vol[k][d];
                for (std::size_t b = 0; b < B; ++b) quanto[b] += q[b * K + k] * vol[k][d];
            }
            for (std::size_t a = 0; a < K; ++a)
                for (std::size_t b = 0; b < K; ++b) quad += S[a] * R[a * K + b] * S[b];
            for (std::size_t a = 0; a < Kr; ++a) {
                Sr[a] += vs.curve[r][a][d];
                for (std::size_t b = 0; b < K; ++b) quad += Sr[a] * (2.0 * mkt_.corr.rho(mkt_.curves[r].factor_name(a), cv.factor_name(b))) * S[b];
            }
            for (std::size_t b = 0; b < B; ++b) mu[b * Mact_ + d] = 0.5 * cv.h * (quad - prev) - quanto[b];
            prev = quad;
        }
        return mu;
    }
    // Reverso de drift_of: adjuntos de mu -> vols da curva e vol do câmbio do quanto
    void drift_adjoint(std::size_t c, const Vec* bmu, std::vector<Vec>& bvol, std::vector<Vec>& bsig) const {
        const auto& cv = mkt_.curves[c];
        if (cv.drift == CurveDrift::Provided) return;
        const std::size_t K = cv.vol.size();
        const std::vector<double> R = own_correlation(c);
        const bool quanto = !cv.quanto_spot.empty();
        const std::size_t x = quanto ? mkt_.scalar(cv.quanto_spot) : 0;
        std::vector<double> S(K * Mact_, 0.0);
        for (std::size_t k = 0; k < K; ++k)
            for (std::size_t d = 1; d < Mact_; ++d) S[k * Mact_ + d] = S[k * Mact_ + d - 1] + cv.vol[k][d];
        std::vector<Vec> bS(K, Vec{});  // soma dos adjuntos de S_e, e >= d
        const std::size_t r = cv.credit_of.empty() ? c : mkt_.base_of(mkt_.curve(cv.credit_of)), Kr = r == c ? 0 : mkt_.curves[r].vol.size();
        std::vector<double> Sr(Kr * Mact_, 0.0), Rr(Kr * K);
        std::vector<Vec> bSr(Kr, Vec{});
        for (std::size_t a = 0; a < Kr; ++a) {
            for (std::size_t d = 1; d < Mact_; ++d) Sr[a * Mact_ + d] = Sr[a * Mact_ + d - 1] + mkt_.curves[r].vol[a][d];
            for (std::size_t b = 0; b < K; ++b) Rr[a * K + b] = mkt_.corr.rho(mkt_.curves[r].factor_name(a), cv.factor_name(b));
        }
        const std::size_t B = mu_steps(c);
        std::vector<Vec> all(bmu, bmu + Mact_);  // a parte sem quanto é a mesma em todas as faixas
        for (std::size_t b = 1; b < B; ++b)
            for (std::size_t d = 1; d < Mact_; ++d) axpy4(all[d], bmu[b * Mact_ + d], 1.0);
        for (std::size_t d = Mact_; d-- > 1;) {
            Vec bq = all[d];
            if (d + 1 < Mact_) axpy4(bq, all[d + 1], -1.0);
            for (std::size_t a = 0; a < Kr; ++a) {
                double RS = 0.0;
                for (std::size_t b = 0; b < K; ++b) RS += Rr[a * K + b] * S[b * Mact_ + d];
                axpy4(bSr[a], bq, cv.h * RS);
                axpy4(bvol[vol_begin_[r] + a * Mact_ + d], bSr[a], 1.0);
            }
            for (std::size_t k = 0; k < K; ++k) {
                double RS = 0.0;
                for (std::size_t b = 0; b < K; ++b) RS += R[k * K + b] * S[b * Mact_ + d];
                for (std::size_t a = 0; a < Kr; ++a) RS += Rr[a * K + k] * Sr[a * Mact_ + d];
                axpy4(bS[k], bq, 0.5 * cv.h * 2.0 * RS);
                Vec& out = bvol[vol_begin_[c] + k * Mact_ + d];
                axpy4(out, bS[k], 1.0);
                if (quanto) {
                    const double rho = mkt_.corr.rho(cv.factor_name(k), cv.quanto_spot);
                    for (std::size_t b = 0; b < B; ++b) {
                        axpy4(out, bmu[b * Mact_ + d], -sg_[sig_begin_[x] + b] * rho);
                        axpy4(bsig[sig_begin_[x] + b], bmu[b * Mact_ + d], -cv.vol[k][d] * rho);
                    }
                }
            }
        }
    }

    std::uint32_t node_for(double t, const std::string& id) const {
        const int d = to_day(t, id);
        if (d < 0 || d >= static_cast<int>(node_of_day_.size()) || node_of_day_[d] == kNone ||
            (cfg_.grid == GridKind::Monthly && !cfg_.event_nodes && d % kDaysPerBucket))
            throw std::invalid_argument("Trade " + id + ": data fora da grade (use event_nodes ou a grade diaria)");
        return node_of_day_[d];
    }

    // Fator de uma perna CDI vira: valor ao par por nó (leverage 1) + fluxos fixos e lognormais.
    //  Com leverage 1,  E_t[D(t,T) A_[S,T]] = P(t,S)  se t < S, e  B(t)/B(S)  se t >= S. Logo
    //     V(t) = N_j g_j B(t)/B(S_j) + sum_{l>j} P(t,S_l) N_l (g_l - 1)  [+ aditivo: N s tau P(t,T)]
    //  e spread e amortização custam só fluxos fixos ("virtuais": o de S_l não é um pagamento, é
    //  o que o próximo período vale acima do par).
    template <class Fixed, class Log>
    void compile_cdi(const GenericCdiLeg& l, const std::string& id, std::vector<CdiLeg>& legs, Fixed&& fixed,
                     Log&& log) const {
        if (!l.amort.empty() && l.amort.size() != l.pay_dates.size())
            throw std::invalid_argument("Trade " + id + ": amort precisa de um valor por data de pagamento");
        if (!(l.spread > -1.0)) throw std::invalid_argument("Trade " + id + ": spread do CDI <= -100%");
        const double sign = l.notional < 0.0 ? -1.0 : 1.0, N0 = std::fabs(l.notional);
        double N = N0, S = l.start, paid = 0.0;
        CdiLeg o;
        o.reset.assign(nodes_.size(), 0);
        o.n.assign(nodes_.size(), 0.0);
        bool first = true;
        for (std::size_t j = 0; j < l.pay_dates.size(); ++j) {
            const double T = l.pay_dates[j], tau = T - S;
            if ((j > 0 || l.start != 0.0) && to_day(T, id) <= to_day(S, id))
                throw std::invalid_argument("Trade " + id + ": datas do CDI nao crescentes");
            const double am = j + 1 == l.pay_dates.size() ? N : l.amort.empty() ? 0.0 : l.amort[j];
            if (am < 0.0 || am > N * (1.0 + 1e-12)) throw std::invalid_argument("Trade " + id + ": amortizacao invalida");
            paid += l.amort.empty() ? am : l.amort[j];
            if (to_day(T, id) > 0) {
                const std::uint32_t p = node_for(T, id), s = to_day(S, id) <= 0 ? 0 : node_for(S, id);
                const bool comp = l.spread_kind == CdiSpread::Compounded;
                const double g = comp && l.spread != 0.0 ? std::pow(1.0 + l.spread, tau) : 1.0, a = sign * N;
                const double acc = s == 0 ? l.accrued : 1.0;
                if (!comp && l.spread != 0.0) fixed(p, a * l.spread * tau);
                if (l.leverage == 1.0) {
                    if (first) o.begin = s;
                    if (s > 0) fixed(s, first ? a * g : a * (g - 1.0));
                    for (std::size_t i = s; i < nodes_.size(); ++i) o.reset[i] = s, o.n[i] = a * g * acc;
                    o.end = p;
                } else {
                    log(p, a * g * acc, std::vector<LogTerm>{{1.0 - l.leverage, p, false}, {l.leverage, s, false}});
                    fixed(p, sign * (am - N));
                }
                first = false;
            }
            N -= am;
            S = T;
        }
        if (first) throw std::invalid_argument("Trade " + id + ": perna CDI sem datas futuras");
        if (std::fabs(paid - N0) > 1e-6 * N0) throw std::invalid_argument("Trade " + id + ": amortizacao nao soma o notional");
        if (o.end) legs.push_back(std::move(o));
    }

    // Perna flutuante -> um FloatFlow por período ainda por pagar
    template <class Want, class SlotOf>
    void compile_float(const GenericFloatLeg& l, const std::string& id, std::vector<FloatFlow>& out, Want&& want, SlotOf&& slot) {
        auto bad = [&](const std::string& m) { return std::invalid_argument("Trade " + id + ": perna flutuante " + m); };
        const int months = tenor_months(l.tenor);
        const std::size_t p = mkt_.curve(l.curve), num = mkt_.curve(mkt_.numeraire);
        const std::size_t x = l.scalar.empty() ? kNone : mkt_.scalar(l.scalar);
        const std::size_t f = l.scalar.empty() ? num : mkt_.curve(mkt_.scalars[x].drift.foreign);
        if (mkt_.base_of(p) != mkt_.base_of(f))
            throw bad("com projecao (" + mkt_.curves[p].name + ") e desconto (" + mkt_.curves[f].name + ") de bases diferentes; use derived_curve");
        if (l.pay_dates.empty() || !(l.accrued > 0.0) || !(l.basis > 0.0) || l.fixing_lag < 0) throw bad("mal definida");
        if (!l.amort.empty() && l.amort.size() != l.pay_dates.size()) throw bad("com amort de tamanho errado");
        if (!l.alpha.empty() && l.alpha.size() != l.pay_dates.size()) throw bad("com alpha de tamanho errado");
        if (l.fixings.size() > l.pay_dates.size()) throw bad("com mais fixings que periodos");
        const bool option = l.option != RateOption::None;
        const double w = l.option == RateOption::Floor ? -1.0 : 1.0;
        if (option && (l.principal || l.spread != 0.0)) throw bad("com cap ou floor: sem principal nem spread");
        const double sign = l.notional < 0.0 ? -1.0 : 1.0;
        double N = std::fabs(l.notional), S = l.start, paid = 0.0;
        for (std::size_t j = 0; j < l.pay_dates.size(); ++j) {
            const double E = l.pay_dates[j];
            const int s = to_day(S, id), e = to_day(E, id);
            if (e <= s) throw bad("com datas nao crescentes");
            const double am = !l.amort.empty() ? l.amort[j] : j + 1 == l.pay_dates.size() ? N : 0.0;
            if (am < 0.0 || am > N * (1.0 + 1e-12)) throw bad("com amortizacao invalida");
            paid += am;
            if (months) {  // meses de calendário têm de 18 a 23 dias úteis: folga de 5 dias por período
                const int want_days = months * kDaysPerBucket;
                if (e - s > want_days + 5 || (j > 0 && e - s < want_days - 5))
                    throw bad("com periodo de " + std::to_string(e - s) + " dias uteis e tenor " + l.tenor);
            }
            if (e > 0) {
                const double alpha = l.period_alpha(j, S, E);
                FloatFlow o;
                o.pay = node_for(E, id);
                o.start = s <= 0 ? 0 : node_for(S, id);
                o.p = static_cast<std::uint32_t>(p);
                o.x = static_cast<std::uint32_t>(x);
                o.a = sign * N;
                o.b = option ? 0.0 : sign * (N * (l.spread * alpha - 1.0) + (l.principal ? am : 0.0));
                if (option) {
                    o.w = w, o.strike = l.compounded_strike ? std::pow(1.0 + l.strike, E - S) : 1.0 + l.strike * alpha;
                    if (!(l.strike > -1.0 && o.strike > 0.0)) throw bad("com strike invalido");
                }
                const std::optional<double> known = months && j < l.fixings.size() ? l.fixings[j] : std::nullopt;
                if (months) {
                    const int u = s - l.fixing_lag;
                    if (known) {
                        const double R = 1.0 + *known * alpha;
                        o.b += o.a * (option ? std::max(w * (R - o.strike), 0.0) : R), o.a = 0.0;
                    } else if (s < 0) {
                        throw bad("com fixing passado sem valor");
                    }
                    o.fix = u <= 0 || known ? 0 : node_for(u / double(kDaysPerYear), id);
                } else {
                    const auto it = std::find(proj_.begin(), proj_.end(), p);
                    o.proj = static_cast<std::uint32_t>(it - proj_.begin());
                    if (it == proj_.end()) proj_.push_back(p);
                    if (s <= 0) o.a *= l.accrued, o.strike /= l.accrued;
                }
                want(f, o.pay);
                o.s_pay = slot(f, o.pay);
                if (o.a != 0.0) {
                    want(p, o.pay);
                    o.s_end = slot(p, o.pay);
                    if (o.start > 0) want(p, o.start), o.s_start = slot(p, o.start);
                    if (option && o.s_pay != kNone) {  // segunda passada
                        Caplet q;
                        q.c = static_cast<std::uint32_t>(mkt_.base_of(p)), q.start = o.start, q.pay = o.pay, q.end = months ? o.fix : o.pay;
                        q.continuous = !months && cfg_.intramonth;
                        const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_;
                        q.var = rate_variance(pm, q, pm.curves[q.c].vol);
                        q.begin = n_conv_, n_conv_ += o.pay;
                        o.opt = static_cast<std::uint32_t>(caplets_.size());
                        caplets_.push_back(std::move(q));
                    }
                }
                out.push_back(o);
            }
            N -= am;
            S = E;
        }
        if (std::fabs(paid - std::fabs(l.notional)) > 1e-6 * std::fabs(l.notional)) throw bad("com amortizacao que nao soma o notional");
    }

    // Quanto o choque de cada fator da curva, num instante, mexe em int_t^x f:  S[gap-1]/12 + theta vol[gap] + first vol[1]
    struct Load {
        int gap = 0;
        double theta = 0.0, first = 0.0;
    };
    struct RatePoint {  // a variância do nó i soma  w a' R a  dos pontos com m >= i,  a = carga(end) - carga(start)
        std::size_t m = 0;
        double w = 0.0;
        std::array<Load, 2> side{};
    };
    // Term SOFR, ou intramonth = false: um ponto por passo, como na simulação (a taxa do mês corrente não anda).
    // CDI e SOFR 1D: a integral em tempo contínuo. O tenor de d meses usa vol[d], do meio de um mês ao meio do outro, e abaixo
    // de 1 mês e meio vale vol[1]. A carga é linear por partes, então Simpson é exato em cada trecho
    std::vector<RatePoint> rate_points(const Caplet& q) const {
        std::vector<RatePoint> out;
        const std::array<int, 2> edge{nodes_[q.pay], nodes_[q.start]};
        if (!q.continuous) {
            for (std::size_t m = 0; m < q.end; ++m) {
                RatePoint p{m, (nodes_[m + 1] - nodes_[m]) / double(kDaysPerYear), {}};
                for (int j = 0; j < 2; ++j) {
                    const int gap = edge[j] / kDaysPerBucket - nodes_[m] / kDaysPerBucket;
                    if (gap > 0) p.side[j] = {gap, (edge[j] % kDaysPerBucket) / double(kDaysPerYear), 0.0};
                }
                out.push_back(p);
            }
            return out;
        }
        // o último tenor sai do prazo do trade, e não do da carteira: o preço não pode depender dos vizinhos
        const int rows = static_cast<int>(mkt_.curves[q.c].vol.at(0).size());
        const int top = std::min(std::max(1, (edge[0] + kDaysPerBucket - 1) / kDaysPerBucket - 1), rows - 1);
        auto load = [&](double days) -> Load {
            if (days <= 0.0) return {};
            if (top < 1) return {0, days / kDaysPerYear, 0.0};
            const int d = std::clamp(static_cast<int>(std::floor(days / kDaysPerBucket + 0.5)), 1, top);
            return {d, (days - (d - 0.5) * kDaysPerBucket) / kDaysPerYear, 0.5 / 12.0};
        };
        for (std::size_t m = 0; m < q.end; ++m) {
            const double lo = nodes_[m], hi = nodes_[m + 1];
            std::vector<double> cut{lo, hi};
            for (int x : edge) {
                if (x > lo && x < hi) cut.push_back(x);
                for (double u = x - 1.5 * kDaysPerBucket - kDaysPerBucket * std::floor((x - 1.5 * kDaysPerBucket - lo) / kDaysPerBucket); u <= x - 1.5 * kDaysPerBucket && u < hi; u += kDaysPerBucket)
                    if (u > lo) cut.push_back(u);
            }
            std::sort(cut.begin(), cut.end());
            for (std::size_t c = 0; c + 1 < cut.size(); ++c) {
                const double a = cut[c], b = cut[c + 1];
                if (b - a < 1e-9) continue;
                for (int k = 0; k < 3; ++k) {
                    const double u = a + 0.5 * k * (b - a);
                    out.push_back({m, (k == 1 ? 4.0 : 1.0) * (b - a) / (6.0 * kDaysPerYear), {load(edge[0] - u), load(edge[1] - u)}});
                }
            }
        }
        return out;
    }
    // Por nó: variância de ln R = int_S^E f até a taxa ficar conhecida
    template <class T>
    std::vector<T> rate_variance(const GenericMarket& mkt, const Caplet& q, const std::vector<std::vector<T>>& vol) const {
        std::vector<T> v(nodes_.size(), T(0.0));
        const auto& cv = mkt.curves[q.c];
        const std::size_t K = cv.vol.size();
        std::vector<std::string> names;
        for (std::size_t k = 0; k < K; ++k) names.push_back(cv.factor_name(k));
        const auto R = mkt.corr.submatrix(names);
        const auto S = cumulate(vol);
        std::vector<T> a(K);
        const auto points = rate_points(q);
        std::size_t n = points.size();
        for (std::size_t m = q.end; m-- > 0;) {
            v[m] = v[m + 1];
            for (; n > 0 && points[n - 1].m == m; --n) {
                const RatePoint& p = points[n - 1];
                for (std::size_t k = 0; k < K; ++k) {
                    a[k] = T(0.0);
                    for (int j = 0; j < 2; ++j) {
                        const Load& l = p.side[j];
                        const double sign = j ? -1.0 : 1.0;
                        if (l.gap > 0) a[k] += sign / 12.0 * S[k][static_cast<std::size_t>(l.gap - 1)];
                        if (l.theta != 0.0) a[k] += sign * l.theta * vol[k][static_cast<std::size_t>(l.gap)];
                        if (l.first != 0.0) a[k] += sign * l.first * vol[k][1];
                    }
                }
                T quad(0.0);
                for (std::size_t i = 0; i < K; ++i)
                    for (std::size_t j = 0; j < K; ++j) quad += a[i] * R[i * K + j] * a[j];
                v[m] += quad * p.w;
            }
        }
        return v;
    }
    // Reverso: adjunto da variância de cada nó -> vols da curva
    void rate_variance_adjoint(const Caplet& q, const Vec* bv, std::vector<Vec>& bvol) const {
        if (Mact_ < 2) return;  // carteira toda dentro do 1o mês: o motor não tem vega de tenor nenhum
        const auto& vol = mkt_.curves[q.c].vol;
        const std::size_t K = vol.size();
        const auto R = own_correlation(q.c);
        const auto S = cumulate(vol);
        std::vector<Vec> bS(K * Mact_, Vec{});
        std::vector<double> a(K);
        Vec cum{};  // a variância do nó i soma os passos m >= i
        std::size_t next = 0;
        for (const RatePoint& p : rate_points(q)) {
            for (; next <= p.m; ++next) axpy4(cum, bv[next], 1.0);
            for (std::size_t k = 0; k < K; ++k) {
                a[k] = 0.0;
                for (int j = 0; j < 2; ++j) {
                    const Load& l = p.side[j];
                    const double x = (l.gap > 0 ? S[k][static_cast<std::size_t>(l.gap - 1)] / 12.0 : 0.0) + (l.theta != 0.0 ? l.theta * vol[k][static_cast<std::size_t>(l.gap)] : 0.0) + (l.first != 0.0 ? l.first * vol[k][1] : 0.0);
                    a[k] += j ? -x : x;
                }
            }
            for (std::size_t k = 0; k < K; ++k) {
                double g = 0.0;
                for (std::size_t j = 0; j < K; ++j) g += 2.0 * p.w * R[k * K + j] * a[j];
                for (int j = 0; j < 2; ++j) {
                    const Load& l = p.side[j];
                    const double s = j ? -g : g;
                    const std::size_t at = vol_begin_[q.c] + k * Mact_;
                    if (l.gap > 0) axpy4(bS[k * Mact_ + static_cast<std::size_t>(l.gap - 1)], cum, s / 12.0);
                    if (l.theta != 0.0) axpy4(bvol[at + static_cast<std::size_t>(l.gap)], cum, s * l.theta);
                    if (l.first != 0.0) axpy4(bvol[at + 1], cum, s * l.first);
                }
            }
        }
        for (std::size_t k = 0; k < K; ++k) {
            Vec s{};
            for (std::size_t d = Mact_; d-- > 1;) axpy4(s, bS[k * Mact_ + d], 1.0), axpy4(bvol[vol_begin_[q.c] + k * Mact_ + d], s, 1.0);
        }
    }

    // K(t) de um fluxo lognormal, exato para o esquema simulado. No passo m -> m+1 o choque de
    // D_x é -sum_{b > b_m} s_num[b - b_m] dt_b, e o de Q_x é o mesmo com a curva estrangeira mais
    // sigma_S dW_S (as parcelas da curva doméstica se cancelam).
    struct ConvexityFactors {  // [num#k ..., e por ativo: for#k ..., ativo], e a correlação deles
        struct Asset {
            std::size_t x = 0, fgn = 0, off = 0, spot = 0;
        };
        std::size_t num = 0, F = 0;
        std::vector<Asset> assets;
        std::vector<double> R;
        const Asset* of(const LogTerm& t) const {
            if (!t.index) return nullptr;
            for (const auto& a : assets)
                if (a.x == t.x) return &a;
            throw std::logic_error("LogFlow: ativo sem fatores");
        }
    };
    ConvexityFactors convexity_factors(const GenericMarket& mkt, const std::vector<LogTerm>& terms) const {
        ConvexityFactors o;
        o.num = mkt.curve(mkt.numeraire);
        std::vector<std::string> names;
        for (std::size_t k = 0; k < mkt.curves[o.num].vol.size(); ++k) names.push_back(mkt.curves[o.num].factor_name(k));
        for (const auto& t : terms) {
            if (!t.index || std::any_of(o.assets.begin(), o.assets.end(), [&](const auto& a) { return a.x == t.x; })) continue;
            ConvexityFactors::Asset a;
            a.x = t.x, a.fgn = mkt.base_of(mkt.curve(mkt.scalars[t.x].drift.foreign)), a.off = names.size();
            for (std::size_t k = 0; k < mkt.curves[a.fgn].vol.size(); ++k) names.push_back(mkt.curves[a.fgn].factor_name(k));
            a.spot = names.size();
            names.push_back(mkt.scalars[t.x].name);
            o.assets.push_back(a);
        }
        o.F = names.size();
        o.R.resize(o.F * o.F);  // por nome: a curva estrangeira pode ser a própria doméstica
        for (std::size_t a = 0; a < o.F; ++a)
            for (std::size_t b = 0; b < o.F; ++b)
                o.R[a * o.F + b] = names[a] == names[b] ? 1.0 : mkt.corr.rho(names[a], names[b]);
        return o;
    }
    template <class T>
    static std::vector<std::vector<T>> cumulate(std::vector<std::vector<T>> S) {
        for (auto& row : S) {
            row[0] = T(0.0);
            for (std::size_t d = 1; d < row.size(); ++d) row[d] += row[d - 1];
        }
        return S;
    }
    template <class T>
    std::vector<T> log_convexity(const GenericMarket& mkt, const std::vector<LogTerm>& terms, const VolSet<T>& vs) const {
        std::vector<T> K(nodes_.size(), T(0.0));
        const ConvexityFactors cf = convexity_factors(mkt, terms);
        const std::size_t F = cf.F;
        const auto Sn = cumulate(vs.curve[cf.num]);
        std::vector<std::vector<std::vector<T>>> Sf;
        for (const auto& a : cf.assets) Sf.push_back(cumulate(vs.curve[a.fgn]));
        auto quad = [&](const std::vector<T>& v) {
            T q(0.0);
            for (std::size_t a = 0; a < F; ++a)
                for (std::size_t b = 0; b < F; ++b) q += v[a] * cf.R[a * F + b] * v[b];
            return q;
        };
        std::vector<T> one(F), all(F);
        for (std::size_t m = nodes_.size() - 1; m-- > 0;) {
            const double dt = (nodes_[m + 1] - nodes_[m]) / double(kDaysPerYear);
            const int bm = nodes_[m] / kDaysPerBucket;
            std::fill(all.begin(), all.end(), T(0.0));
            T sum(0.0);
            bool live = false;
            for (const auto& t : terms) {
                if (m >= t.node) continue;  // já conhecido
                live = true;
                std::fill(one.begin(), one.end(), T(0.0));
                const int gap = nodes_[t.node] / kDaysPerBucket - bm;
                const double th = (nodes_[t.node] % kDaysPerBucket) / double(kDaysPerYear);
                const auto* as = cf.of(t);
                const auto& vol = vs.curve[as ? as->fgn : cf.num];
                const auto& S = as ? Sf[static_cast<std::size_t>(as - cf.assets.data())] : Sn;
                for (std::size_t k = 0; k < vol.size() && gap > 0; ++k) {
                    T load = S[k][static_cast<std::size_t>(gap - 1)] / 12.0;
                    if (th > 0.0) load += th * vol[k][static_cast<std::size_t>(gap)];
                    one[(as ? as->off : 0) + k] = -load;
                }
                if (as) one[as->spot] = vs.sigma[t.x][&mkt == &mkt_ ? seg_at_[t.x * nodes_.size() + m] : mkt.scalars[t.x].vol_steps() == 1 ? 0 : mkt.scalars[t.x].vol_shape.bucket(node_time(m))];
                sum += t.c * quad(one);
                for (std::size_t a = 0; a < F; ++a) all[a] += t.c * one[a];
            }
            K[m] = K[m + 1];
            if (live) K[m] += 0.5 * dt * (quad(all) - sum);
        }
        return K;
    }
    // Reverso de log_convexity: bK por nó -> vols das curvas e do ativo
    void convexity_adjoint(const LogFlow& l, const Vec* bK, std::vector<Vec>& bvol, std::vector<Vec>& bsig) const {
        const ConvexityFactors cf = convexity_factors(mkt_, l.terms);
        const std::size_t F = cf.F;
        const auto Sn = cumulate(mkt_.curves[cf.num].vol);
        std::vector<std::vector<std::vector<double>>> Sf;
        for (const auto& a : cf.assets) Sf.push_back(cumulate(mkt_.curves[a.fgn].vol));
        std::vector<double> one(l.terms.size() * F), all(F), Ra(F);
        std::vector<Vec> bS(F * Mact_, Vec{});  // adjunto da soma acumulada de cada fator
        auto times_R = [&](const double* v, std::size_t a) {
            double s = 0.0;
            for (std::size_t b = 0; b < F; ++b) s += cf.R[a * F + b] * v[b];
            return s;
        };
        Vec cum{};  // K(t_i) soma os passos m >= i
        for (std::size_t m = 0; m < l.nodes; ++m) {
            axpy4(cum, bK[m], 1.0);
            const double dt = (nodes_[m + 1] - nodes_[m]) / double(kDaysPerYear);
            const int bm = nodes_[m] / kDaysPerBucket;
            for (int pass = 0; pass < 2; ++pass) {
                if (pass == 0) std::fill(all.begin(), all.end(), 0.0);
                if (pass == 1)
                    for (std::size_t a = 0; a < F; ++a) Ra[a] = times_R(all.data(), a);
                for (std::size_t j = 0; j < l.terms.size(); ++j) {
                    const LogTerm& t = l.terms[j];
                    if (m >= t.node) continue;
                    double* o = &one[j * F];
                    const auto* as = cf.of(t);
                    const std::size_t off = as ? as->off : 0, c = as ? as->fgn : cf.num, x = t.x;
                    const int gap = nodes_[t.node] / kDaysPerBucket - bm;
                    const double th = (nodes_[t.node] % kDaysPerBucket) / double(kDaysPerYear);
                    const std::size_t KK = mkt_.curves[c].vol.size();
                    if (pass == 0) {
                        std::fill(o, o + F, 0.0);
                        for (std::size_t k = 0; k < KK && gap > 0; ++k)
                            o[off + k] = -((as ? Sf[static_cast<std::size_t>(as - cf.assets.data())] : Sn)[k][static_cast<std::size_t>(gap - 1)] / 12.0 +
                                           (th > 0.0 ? th * mkt_.curves[c].vol[k][static_cast<std::size_t>(gap)] : 0.0));
                        if (as) o[as->spot] = step_sigma(x, m);
                        for (std::size_t a = 0; a < F; ++a) all[a] += t.c * o[a];
                        continue;
                    }
                    // d/d one = dt c ( R all - R one )
                    for (std::size_t k = 0; k < KK && gap > 0; ++k) {
                        const double g = -dt * t.c * (Ra[off + k] - times_R(o, off + k));
                        axpy4(bS[(off + k) * Mact_ + static_cast<std::size_t>(gap - 1)], cum, g / 12.0);
                        if (th > 0.0) axpy4(bvol[vol_begin_[c] + k * Mact_ + static_cast<std::size_t>(gap)], cum, g * th);
                    }
                    if (as) axpy4(bsig[sig_begin_[x] + seg_at_[x * nodes_.size() + m]], cum, dt * t.c * (Ra[as->spot] - times_R(o, as->spot)));
                }
            }
        }
        auto spread = [&](std::size_t c, std::size_t off) {
            for (std::size_t k = 0; k < mkt_.curves[c].vol.size(); ++k) {
                Vec s{};
                for (std::size_t d = Mact_; d-- > 1;) {
                    axpy4(s, bS[(off + k) * Mact_ + d], 1.0);
                    axpy4(bvol[vol_begin_[c] + k * Mact_ + d], s, 1.0);
                }
            }
        };
        spread(cf.num, 0);
        for (const auto& a : cf.assets) spread(a.fgn, a.off);
    }

    // Por passo: quanto cada fator mexe em ln F(t, nó `end`): + carga da curva doméstica, - a da estrangeira, + sigma do ativo
    template <class T>
    std::vector<T> forward_variance(const GenericMarket& mkt, std::uint32_t x, std::uint32_t end, const VolSet<T>& vs) const {
        const ConvexityFactors cf = convexity_factors(mkt, {LogTerm{1.0, end, true, kNone, x}});
        const auto& as = cf.assets.front();
        const auto Sd = cumulate(vs.curve[cf.num]), Sf = cumulate(vs.curve[as.fgn]);
        std::vector<T> v(nodes_.size(), T(0.0)), a(cf.F);
        for (std::size_t m = end; m-- > 0;) {
            const int gap = nodes_[end] / kDaysPerBucket - nodes_[m] / kDaysPerBucket;
            const double th = (nodes_[end] % kDaysPerBucket) / double(kDaysPerYear);
            auto load = [&](const auto& S, const auto& vol, std::size_t k) {
                T l(0.0);
                if (gap > 0) l += S[k][static_cast<std::size_t>(gap - 1)] / 12.0;
                if (gap > 0 && th > 0.0) l += th * vol[k][static_cast<std::size_t>(gap)];
                return l;
            };
            for (std::size_t k = 0; k < Sd.size(); ++k) a[k] = load(Sd, vs.curve[cf.num], k);
            for (std::size_t k = 0; k < Sf.size(); ++k) a[as.off + k] = -load(Sf, vs.curve[as.fgn], k);
            a[as.spot] = vs.sigma[x][&mkt == &mkt_ ? seg_at_[x * nodes_.size() + m] : mkt.scalars[x].vol_steps() == 1 ? 0 : mkt.scalars[x].vol_shape.bucket(node_time(m))];
            T quad(0.0);
            for (std::size_t i = 0; i < cf.F; ++i)
                for (std::size_t j = 0; j < cf.F; ++j) quad += a[i] * cf.R[i * cf.F + j] * a[j];
            v[m] = v[m + 1] + quad * ((nodes_[m + 1] - nodes_[m]) / double(kDaysPerYear));
        }
        return v;
    }
    // Reverso: adjunto da variância de cada nó -> vols das duas curvas e do ativo
    void forward_variance_adjoint(const ForwardVar& q, const Vec* bv, std::vector<Vec>& bvol, std::vector<Vec>& bsig) const {
        const ConvexityFactors cf = convexity_factors(mkt_, {LogTerm{1.0, q.end, true, kNone, q.x}});
        const auto& as = cf.assets.front();
        const std::array<std::size_t, 2> curve{cf.num, as.fgn}, off{0, as.off};
        const std::array<std::vector<std::vector<double>>, 2> S{cumulate(mkt_.curves[cf.num].vol), cumulate(mkt_.curves[as.fgn].vol)};
        std::vector<Vec> bS(cf.F * Mact_, Vec{});
        std::vector<double> a(cf.F);
        Vec cum{};
        for (std::size_t m = 0; m < q.end; ++m) {
            axpy4(cum, bv[m], 1.0);
            const double dt = (nodes_[m + 1] - nodes_[m]) / double(kDaysPerYear), th = (nodes_[q.end] % kDaysPerBucket) / double(kDaysPerYear);
            const int gap = nodes_[q.end] / kDaysPerBucket - nodes_[m] / kDaysPerBucket;
            for (int c = 0; c < 2; ++c)
                for (std::size_t k = 0; k < S[c].size(); ++k)
                    a[off[c] + k] = gap <= 0 ? 0.0 : (c ? -1.0 : 1.0) * (S[c][k][static_cast<std::size_t>(gap - 1)] / 12.0 + (th > 0.0 ? th * mkt_.curves[curve[c]].vol[k][static_cast<std::size_t>(gap)] : 0.0));
            a[as.spot] = step_sigma(q.x, m);
            auto grad = [&](std::size_t i) {
                double g = 0.0;
                for (std::size_t j = 0; j < cf.F; ++j) g += 2.0 * dt * cf.R[i * cf.F + j] * a[j];
                return g;
            };
            for (int c = 0; c < 2 && gap > 0; ++c)
                for (std::size_t k = 0; k < S[c].size(); ++k) {
                    const double g = (c ? -1.0 : 1.0) * grad(off[c] + k);
                    axpy4(bS[(off[c] + k) * Mact_ + static_cast<std::size_t>(gap - 1)], cum, g / 12.0);
                    if (th > 0.0) axpy4(bvol[vol_begin_[curve[c]] + k * Mact_ + static_cast<std::size_t>(gap)], cum, g * th);
                }
            axpy4(bsig[sig_begin_[q.x] + seg_at_[q.x * nodes_.size() + m]], cum, grad(as.spot));
        }
        for (int c = 0; c < 2; ++c)
            for (std::size_t k = 0; k < S[c].size(); ++k) {
                Vec s{};
                for (std::size_t d = Mact_; d-- > 1;) axpy4(s, bS[(off[c] + k) * Mact_ + d], 1.0), axpy4(bvol[vol_begin_[curve[c]] + k * Mact_ + d], s, 1.0);
            }
    }

    // Fatores de um RateCov num passo: quanto cada um mexe em ln do forward do ativo s para o dia d. O sigma fica à parte, em sig
    struct CovSetup {
        ConvexityFactors cf;
        std::vector<const ConvexityFactors::Asset*> as;
        std::size_t K = 0;                              // fatores da curva do numerário
        std::vector<std::vector<std::array<std::uint8_t, 2>>> form;  // (perfil 1, perfil 2) por canal
    };
    static constexpr std::uint8_t kLagProfile = 9;
    CovSetup cov_setup(const GenericMarket& mkt, const RateCov& q) const {
        CovSetup o;
        std::vector<LogTerm> t;
        for (auto x : q.assets) t.push_back({1.0, 0, true, kNone, x});
        o.cf = convexity_factors(mkt, t);
        for (const auto& u : t) o.as.push_back(o.cf.of(u));
        o.K = mkt.curves[o.cf.num].vol.size();
        // perfis: 0 a_j, 1 A_j, 2 a_L, do ativo 0; +3, do ativo 1; +6, do ativo 0 menos o 1; kLagProfile: n_T - n_j
        if (q.kind == FlowKind::Scalar) o.form = {{{0, kLagProfile}}};
        else if (q.kind == FlowKind::Asian) o.form = {{{0, 1}}, {{0, 2}}, {{2, 2}}};
        else if (q.kind == FlowKind::Ratio) o.form = {{{6, 7}}, {{6, 5}}, {{5, 5}}};
        else o.form = {{{0, 1}}, {{3, 4}}, {{0, 4}, {3, 1}}};
        o.form.resize(q.channels());
        return o;
    }
    // Carga dos fatores de juros em ln do forward para o dia d, no passo m: v[k] (numerário) e v[K..] (estrangeira de cada ativo)
    template <class Put>
    void cov_loads(const GenericMarket& mkt, const CovSetup& s, std::size_t m, int d, Put&& put) const {
        const int gap = d / kDaysPerBucket - nodes_[m] / kDaysPerBucket;
        if (gap <= 0) return;
        const double th = (d % kDaysPerBucket) / double(kDaysPerYear);
        for (std::size_t k = 0; k < s.K; ++k) put(k, s.cf.num, k, static_cast<std::size_t>(gap), th, 1.0);
        for (const auto* a : s.as)
            for (std::size_t k = 0; k < mkt.curves[a->fgn].vol.size(); ++k) put(a->off + k, a->fgn, k, static_cast<std::size_t>(gap), th, -1.0);
    }
    double cov_sign(const CovSetup& s, std::size_t profile, std::size_t f) const {  // peso do fator f no perfil
        const std::size_t who = profile / 3;
        auto has = [&](std::size_t a) { return f < s.K || (f >= s.as[a]->off && f <= s.as[a]->spot); };
        if (who < 2) return has(who) ? 1.0 : 0.0;
        if (profile == kLagProfile) return f < s.K ? 1.0 : 0.0;
        return f < s.K ? 0.0 : has(0) ? 1.0 : -1.0;  // na razão, a curva do numerário se cancela
    }
    double cov_scale(const CovSetup& s, std::size_t ch) const { return 1.0 / double(s.form[ch].size()); }
    template <class T>
    T cov_sigma(const GenericMarket& mkt, const VolSet<T>& vs, std::size_t x, std::size_t m) const {
        return vs.sigma[x][&mkt == &mkt_ ? seg_at_[x * nodes_.size() + m] : mkt.scalars[x].vol_steps() == 1 ? 0 : mkt.scalars[x].vol_shape.bucket(node_time(m))];
    }
    template <class T>
    std::vector<T> rate_cov(const GenericMarket& mkt, const RateCov& q, const VolSet<T>& vs) const {
        const CovSetup s = cov_setup(mkt, q);
        const std::size_t n = q.day.size(), F = s.cf.F, C = q.channels();
        std::map<std::size_t, std::vector<std::vector<T>>> S;
        S.emplace(s.cf.num, cumulate(vs.curve[s.cf.num]));
        for (const auto* a : s.as) if (!S.count(a->fgn)) S.emplace(a->fgn, cumulate(vs.curve[a->fgn]));
        std::vector<T> out(C * q.end * n, T(0.0)), one(F), tail(F), avg(F), last(F), sig(F), gap(F);
        const bool lag = q.kind == FlowKind::Scalar;
        std::vector<char> spot(F, 0);
        for (const auto* a : s.as) spot[a->spot] = 1;
        auto fill = [&](std::size_t m, int d, std::vector<T>& v) {
            std::fill(v.begin(), v.end(), T(0.0));
            cov_loads(mkt, s, m, d, [&](std::size_t f, std::size_t c, std::size_t k, std::size_t gap, double th, double sign) {
                v[f] = S.at(c)[k][gap - 1] * (sign / 12.0);
                if (th > 0.0) v[f] += vs.curve[c][k][gap] * (sign * th);
            });
        };
        for (std::size_t m = q.end; m-- > 0;) {
            for (const auto* a : s.as) sig[a->spot] = cov_sigma(mkt, vs, a->x, m);
            if (C > 1 || lag) fill(m, q.last, last);
            std::fill(tail.begin(), tail.end(), T(0.0));
            double sum = 0.0;
            for (std::size_t j = n; j-- > 0;) {
                for (std::size_t ch = 0; m + 1 < q.end && ch < C; ++ch) out[q.at(ch, m, j)] = out[q.at(ch, m + 1, j)];
                const bool line = C > 1 && j == 0;  // o canal 2 de Asian e Ratio não depende de j
                if (q.day[j] <= nodes_[m] && !line) continue;
                fill(m, q.day[j], one);
                for (std::size_t f = 0; f < F; ++f) avg[f] = (one[f] * q.w[j] + tail[f] * 2.0) * (1.0 / (q.w[j] + 2.0 * sum));
                if (lag)
                    for (std::size_t f = 0; f < F; ++f) gap[f] = last[f] - one[f];
                for (std::size_t ch = 0; ch < C; ++ch) {
                    const bool fixed = s.form[ch][0][0] % 3 == 2;
                    if (fixed && j > 0) continue;
                    const int to = std::min(nodes_[m + 1], fixed ? q.last : q.day[j]) - nodes_[m];
                    if (to <= 0) continue;
                    T inc(0.0);
                    for (const auto& pr : s.form[ch]) {
                        auto part = [&](std::size_t p) -> const std::vector<T>& { return p == kLagProfile ? gap : p % 3 == 0 ? one : p % 3 == 1 ? avg : last; };
                        const auto &u = part(pr[0]), &v = part(pr[1]);
                        for (std::size_t a = 0; a < F; ++a) {
                            const double ga = cov_sign(s, pr[0], a);
                            if (ga == 0.0) continue;
                            T r(0.0);
                            for (std::size_t b = 0; b < F; ++b) {
                                const double c = ga * cov_sign(s, pr[1], b) * s.cf.R[a * F + b];
                                if (c != 0.0 && !(spot[a] && spot[b])) r += (spot[b] ? sig[b] : v[b]) * c;
                            }
                            inc += (spot[a] ? sig[a] : u[a]) * r;
                        }
                    }
                    out[q.at(ch, m, j)] += inc * (cov_scale(s, ch) * to / double(kDaysPerYear));
                }
                for (std::size_t f = 0; f < F; ++f) tail[f] += one[f] * q.w[j];
                sum += q.w[j];
            }
        }
        return out;
    }
    // Reverso de rate_cov: adjunto de cada entrada da tabela -> vols das curvas e dos ativos
    void rate_cov_adjoint(const RateCov& q, const Vec* bar, std::vector<Vec>& bvol, std::vector<Vec>& bsig) const {
        const CovSetup s = cov_setup(mkt_, q);
        const std::size_t n = q.day.size(), F = s.cf.F, C = q.channels();
        std::map<std::size_t, std::vector<std::vector<double>>> S;
        std::map<std::size_t, std::vector<Vec>> bS;
        auto add = [&](std::size_t c) { if (!S.count(c)) S.emplace(c, cumulate(mkt_.curves[c].vol)), bS.emplace(c, std::vector<Vec>(mkt_.curves[c].vol.size() * Mact_, Vec{})); };
        add(s.cf.num);
        for (const auto* a : s.as) add(a->fgn);
        std::vector<char> spot(F, 0);
        for (const auto* a : s.as) spot[a->spot] = 1;
        const bool lag = q.kind == FlowKind::Scalar;
        std::vector<double> one(n * F), avg(n * F), last(F), sig(F), tail(F), den(n), gap(lag ? n * F : 0);
        std::vector<Vec> bg(lag ? n * F : 0);
        std::vector<Vec> cum(C * n, Vec{}), b1(n * F), b2(n * F), bl(F), bt(F);
        auto fill = [&](std::size_t m, int d, double* v) {
            std::fill(v, v + F, 0.0);
            cov_loads(mkt_, s, m, d, [&](std::size_t f, std::size_t c, std::size_t k, std::size_t gap, double th, double sign) {
                v[f] = sign * (S.at(c)[k][gap - 1] / 12.0 + (th > 0.0 ? th * mkt_.curves[c].vol[k][gap] : 0.0));
            });
        };
        auto back = [&](std::size_t m, int d, const Vec* v) {
            cov_loads(mkt_, s, m, d, [&](std::size_t f, std::size_t c, std::size_t k, std::size_t gap, double th, double sign) {
                axpy4(bS.at(c)[k * Mact_ + gap - 1], v[f], sign / 12.0);
                if (th > 0.0) axpy4(bvol[vol_begin_[c] + k * Mact_ + gap], v[f], sign * th);
            });
        };
        for (std::size_t m = 0; m < q.end; ++m) {
            for (std::size_t ch = 0; ch < C; ++ch)
                for (std::size_t j = 0; j < n; ++j) axpy4(cum[ch * n + j], bar[q.at(ch, m, j)], 1.0);
            for (const auto* a : s.as) sig[a->spot] = step_sigma(a->x, m);
            if (C > 1 || lag) fill(m, q.last, last.data());
            std::fill(tail.begin(), tail.end(), 0.0);
            double sum = 0.0;
            for (std::size_t j = n; j-- > 0;) {
                fill(m, q.day[j], &one[j * F]);
                den[j] = 1.0 / (q.w[j] + 2.0 * sum), sum += q.w[j];
                for (std::size_t f = 0; f < F; ++f) avg[j * F + f] = (one[j * F + f] * q.w[j] + 2.0 * tail[f]) * den[j], tail[f] += one[j * F + f] * q.w[j];
            }
            std::fill(bg.begin(), bg.end(), Vec{});
            for (std::size_t e = 0; e < gap.size(); ++e) gap[e] = last[e % F] - one[e];
            std::fill(b1.begin(), b1.end(), Vec{}), std::fill(b2.begin(), b2.end(), Vec{}), std::fill(bl.begin(), bl.end(), Vec{});
            for (std::size_t ch = 0; ch < C; ++ch) {
                const bool fixed = s.form[ch][0][0] % 3 == 2;
                for (std::size_t j = 0; j < (fixed ? 1 : n); ++j) {
                    const int to = std::min(nodes_[m + 1], fixed ? q.last : q.day[j]) - nodes_[m];
                    if (to <= 0) continue;
                    const double e = cov_scale(s, ch) * to / double(kDaysPerYear);
                    for (const auto& pr : s.form[ch])
                        for (int side = 0; side < 2; ++side) {  // R é simétrica: d/d um lado = R vezes o outro
                            const std::size_t p = pr[side], o = pr[1 - side];
                            const double* v = o == kLagProfile ? &gap[j * F] : o % 3 == 0 ? &one[j * F] : o % 3 == 1 ? &avg[j * F] : last.data();
                            Vec* to_bar = p == kLagProfile ? &bg[j * F] : p % 3 == 0 ? &b1[j * F] : p % 3 == 1 ? &b2[j * F] : bl.data();
                            for (std::size_t a = 0; a < F; ++a) {
                                const double ga = cov_sign(s, p, a);
                                if (ga == 0.0) continue;
                                double r = 0.0;
                                for (std::size_t b = 0; b < F; ++b)
                                    if (!(spot[a] && spot[b])) r += cov_sign(s, o, b) * s.cf.R[a * F + b] * (spot[b] ? sig[b] : v[b]);
                                if (!spot[a]) { axpy4(to_bar[a], cum[ch * n + j], e * ga * r); continue; }
                                for (const auto* x : s.as)
                                    if (x->spot == a) axpy4(bsig[sig_begin_[x->x] + seg_at_[x->x * nodes_.size() + m]], cum[ch * n + j], e * ga * r);
                            }
                        }
                }
            }
            for (std::size_t e = 0; e < bg.size(); ++e) axpy4(bl[e % F], bg[e], 1.0), axpy4(b1[e], bg[e], -1.0);
            std::fill(bt.begin(), bt.end(), Vec{});
            for (std::size_t j = 0; j < n; ++j) {  // bt: adjunto de `tail` somado sobre os fixings anteriores
                for (std::size_t f = 0; f < F; ++f) {
                    axpy4(b1[j * F + f], b2[j * F + f], q.w[j] * den[j]), axpy4(b1[j * F + f], bt[f], q.w[j]);
                    axpy4(bt[f], b2[j * F + f], 2.0 * den[j]);
                }
                back(m, q.day[j], &b1[j * F]);
            }
            if (C > 1 || lag) back(m, q.last, bl.data());
        }
        for (const auto& [c, b] : bS)
            for (std::size_t k = 0; k < mkt_.curves[c].vol.size(); ++k) {
                Vec v{};
                for (std::size_t d = Mact_; d-- > 1;) axpy4(v, b[k * Mact_ + d], 1.0), axpy4(bvol[vol_begin_[c] + k * Mact_ + d], v, 1.0);
            }
    }
    // Acha ou cria a tabela. Trades com os mesmos ativos, dias e pesos a dividem
    std::uint32_t cov_for(FlowKind kind, std::vector<std::uint32_t> assets, std::vector<int> day, std::vector<double> w, int last) {
        for (auto x : assets)
            if (!(kind == FlowKind::Scalar ? cfg_.fixing_lag : cfg_.option_rate_vol) || !mkt_.scalars[x].drift.rate_differential || mkt_.base_of(mkt_.curve(mkt_.scalars[x].drift.dom)) != mkt_.curve(mkt_.numeraire)) return kNone;
        const auto key = std::make_tuple(static_cast<int>(kind), assets, day, w, last);
        if (const auto it = cov_id_.find(key); it != cov_id_.end()) return it->second;
        const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_;
        RateCov q;
        q.kind = kind, q.assets = std::move(assets), q.day = std::move(day), q.w = std::move(w), q.last = last;
        q.end = static_cast<std::uint32_t>(std::lower_bound(nodes_.begin(), nodes_.end(), std::max(last, q.day.back())) - nodes_.begin());
        q.var = rate_cov(pm, q, vols_of(pm));
        q.begin = n_conv_, n_conv_ += q.var.size();
        if (kind == FlowKind::Asian)
            for (double v : q.var) q.boost.push_back(std::exp(v));
        if (kind == FlowKind::Scalar)
            for (double v : q.var) q.boost.push_back(std::exp(-v));
        covs_.push_back(std::move(q));
        return cov_id_[key] = static_cast<std::uint32_t>(covs_.size() - 1);
    }
    template <class Fixes>
    std::uint32_t cov_of(FlowKind kind, std::vector<std::uint32_t> assets, const Fixes& fix, int last) {
        std::vector<int> day;
        std::vector<double> w;
        for (const auto& k : fix) day.push_back(k.day), w.push_back(k.w);
        if (day.empty()) day.push_back(last), w.push_back(1.0);  // strike flutuante com a média toda fixada
        return cov_for(kind, std::move(assets), std::move(day), std::move(w), last);
    }

    // Atraso do fixing: um dia por fixing e, no strike flutuante, o do strike no fim. kNone se todos são pagos no próprio dia
    template <class Fixes>
    std::uint32_t lag_of(std::uint32_t x, const Fixes& fix, std::optional<int> strike, int pay) {
        std::vector<int> day;
        for (const auto& k : fix) day.push_back(k.day);
        if (strike) day.push_back(*strike);
        if (day.empty() || day.front() >= pay) return kNone;
        std::vector<double> w(day.size(), 1.0);
        return cov_for(FlowKind::Scalar, {x}, std::move(day), std::move(w), pay);
    }
    template <class T>
    T lag_factor(const Work<T>& w, std::uint32_t id, std::size_t i, std::size_t j) const {
        if constexpr (std::is_same_v<T, aad::Number>)
            if (w.tv) return w.tv->cov[id][covs_[id].at(0, i, j)];  // já é e^{-c}
        return T(covs_[id].boost[covs_[id].at(0, i, j)]);
    }

    // Situa o dia `d` entre os nós vizinhos e no mês dele, que entra em a.spans se ainda não estava
    template <class Want, class SlotOf>
    typename AsianFlow::Fix locate_fixing(AsianFlow& a, const ScalarRiskFactors& sc, int d, double weight, Want&& want, SlotOf&& slot) {
        AsianFlow::Fix k;
        k.day = d, k.w = weight;
        const auto it = std::lower_bound(nodes_.begin(), nodes_.end(), d);
        k.b = static_cast<std::uint32_t>(it - nodes_.begin()), k.a = *it == d ? k.b : k.b - 1;
        if (k.a != k.b) {
            const double gap = nodes_[k.b] - nodes_[k.a];
            k.u = (d - nodes_[k.a]) / gap, k.var = gap / kDaysPerYear * k.u * (1.0 - k.u);
        }
        // o mês (inicio, fim] que contém o dia; os inícios de mês sempre são nós
        const int m0 = (d - 1) / kDaysPerBucket * kDaysPerBucket;
        const std::uint32_t left = node_of_day_[m0], right = node_of_day_[m0 + kDaysPerBucket];
        if (a.spans.empty() || a.spans.back().left != left) {
            AsianFlow::Span s;
            s.left = left, s.right = right;
            if (sc.drift.rate_differential) {
                const std::size_t dom = mkt_.curve(sc.drift.dom), fgn = mkt_.curve(sc.drift.foreign);
                want(dom, right), want(fgn, right);
                s.r_dom = slot(dom, right), s.r_for = slot(fgn, right);
                if (left > 0) {
                    want(dom, left), want(fgn, left);
                    s.l_dom = slot(dom, left), s.l_for = slot(fgn, left);
                }
            }
            a.spans.push_back(s);
        }
        k.span = static_cast<std::uint32_t>(a.spans.size() - 1);
        return k;
    }

    template <class Want, class SlotOf>
    void compile_average(const GenericFlow& f, const std::string& id, Flow& o, Want&& want, SlotOf&& slot, bool store) {
        auto bad = [&](const char* m) { return std::invalid_argument("Trade " + id + ": media " + m); };
        if (f.scalar.empty()) throw bad("sem ativo");
        const bool fl = f.floating_strike;
        if (f.t_reset || f.reset_fixing || (!fl && (f.t_fix || f.fixing))) throw bad("so combina com t_fix no strike flutuante, e nunca com reset");
        if (fl && (!f.option || f.strike != 0.0)) throw bad("com strike flutuante e so para opcao, com strike = 0");
        const std::size_t x = mkt_.scalar(f.scalar);
        const auto& sc = mkt_.scalars[x];
        if (f.option && !(sc.vol > 0.0 && (fl || f.strike > 0.0))) throw std::invalid_argument("Trade " + id + ": opcao pede vol > 0 e strike > 0");
        AsianFlow a;
        int before = std::numeric_limits<int>::min();
        const int pay = to_day(f.t_pay, id);
        auto locate = [&](int d, double weight) { return locate_fixing(a, sc, d, weight, want, slot); };
        for (const auto& q : f.average) {
            const int d = to_day(q.t, id);
            if (d <= before || d > pay) throw bad("fora de ordem ou depois do pagamento");
            if (!(q.weight > 0.0)) throw bad("com peso <= 0");
            if (q.value.has_value() != (d <= 0)) throw bad(d <= 0 ? "com fixing passado sem valor" : "com valor para um dia futuro");
            before = d;
            if (d <= 0) {
                a.known += q.weight * *q.value;
                continue;
            }
            a.fix.push_back(locate(d, q.weight));
        }
        if (fl) {
            const int d = to_day(f.t_fix.value_or(f.t_pay), id);
            if (d < before || d > pay) throw bad("precisa terminar ate t_fix, e t_fix ate o pagamento");
            if (d <= 0) {
                if (!f.fixing) throw std::invalid_argument("Trade " + id + ": fixing passado sem valor");
                o.a *= std::max((f.call ? 1.0 : -1.0) * (*f.fixing - a.known), 0.0);
                return;
            }
            a.floating = true, a.last = locate(d, 1.0);
        } else if (a.fix.empty()) {  // média completa: fluxo fixo
            o.a *= f.option ? std::max((f.call ? 1.0 : -1.0) * (a.known - f.strike), 0.0) : a.known;
            return;
        }
        o.kind = FlowKind::Asian, o.option = f.option;
        o.x = static_cast<std::uint32_t>(x);
        o.strike = f.strike, o.w = f.call ? 1.0 : -1.0;
        o.mu = sc.drift.mu, o.fx = sc.drift.rate_differential;
        if (!store) return;
        o.asian = static_cast<std::uint32_t>(asians_.size());
        if (f.option)
            for (int d = 0; d <= (fl ? a.last.day : a.fix.back().day); ++d) a.growth.push_back(std::expm1(o.vs * price_variance(x, 0, d)));
        o.lag = lag_of(o.x, a.fix, fl ? std::optional<int>(a.last.day) : std::nullopt, pay);
        if (f.option) o.cov = cov_of(FlowKind::Asian, {o.x}, a.fix, fl ? a.last.day : 0);
        asians_.push_back(std::move(a));
    }

    template <class Want, class SlotOf>
    void compile_daily(const GenericFlow& f, const std::string& id, Flow& o, Want&& want, SlotOf&& slot, bool store) {
        auto bad = [&](const char* m) { return std::invalid_argument("Trade " + id + ": media com a PTAX de cada dia " + m); };
        if (!f.option || f.scalar.empty() || f.average.empty() || f.t_fix || f.fixing || f.t_reset || f.reset_fixing || f.floating_strike) throw bad("so em opcao sobre a media");
        if (!(f.strike > 0.0)) throw bad("pede strike > 0");
        DailyFlow d;
        d.vs = o.vs, d.x = static_cast<std::uint32_t>(mkt_.scalar(f.scalar)), d.y = static_cast<std::uint32_t>(mkt_.scalar(f.per));
        const auto &sx = mkt_.scalars[d.x], &sy = mkt_.scalars[d.y];
        if (sx.jumps_with != sy.name || !sx.drift.rate_differential || !sy.drift.rate_differential || dom_[d.x] != num_ || dom_[d.y] != num_)
            throw bad("pede os dois ativos em RateDifferential contra o numerario, e o primeiro saltando com o segundo");
        const int pay = to_day(f.t_pay, id);
        int before = std::numeric_limits<int>::min();
        for (const auto& q : f.average) {
            const int day = to_day(q.t, id);
            if (day <= before || day > pay || !(q.weight > 0.0)) throw bad("com fixing fora de ordem, depois do pagamento ou com peso <= 0");
            before = day;
            if (q.value.has_value() != (day <= 0) || q.per_value.has_value() != (day <= 0)) throw bad(day <= 0 ? "com fixing passado sem preco ou sem PTAX" : "com valor para um dia futuro");
            if (day <= 0) {
                d.known += q.weight * (*q.value - f.strike) * *q.per_value;
                continue;
            }
            d.u.fix.push_back(locate_fixing(d.u, sx, day, q.weight, want, slot));
            d.v.fix.push_back(locate_fixing(d.v, sy, day, q.weight * f.strike, want, slot));
        }
        const double sign = f.call ? 1.0 : -1.0;
        if (d.u.fix.empty()) {  // tudo fixado: fluxo fixo
            o.a *= std::max(sign * d.known, 0.0);
            return;
        }
        o.kind = FlowKind::Daily, o.option = true, o.w = sign, o.fx = true, o.rfx = RatioFx::Daily, o.x = d.x;
        if (!store) return;
        const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_;
        o.ratio = static_cast<std::uint32_t>(dailies_.size());
        o.lag = lag_of(d.x, d.u.fix, std::nullopt, pay), o.lag_y = lag_of(d.y, d.v.fix, std::nullopt, pay);
        o.cov = d.cov = cov_of(FlowKind::Daily, {d.x, d.y}, d.u.fix, d.u.fix.back().day);
        daily_var_.push_back(daily_var<double>(d, pm, vols_of(pm).sigma, vols_of(mkt_).sigma, d.cov == kNone ? nullptr : &covs_[d.cov].var));
        const auto& v = daily_var_.back();
        auto fixed = [](const std::vector<double>& a) { return std::vector<aad::Number>(a.begin(), a.end()); };
        daily_const_.push_back({fixed(v.gu), fixed(v.gv), fixed(v.guv), fixed(v.bu), fixed(v.bv)});
        dailies_.push_back(std::move(d));
    }
    template <class T>
    DailyVar<T> daily_var(const DailyFlow& d, const GenericMarket& m, const std::vector<std::vector<T>>& sigma, const std::vector<std::vector<T>>& simulated, const std::vector<T>* rates) const {
        DailyVar<T> o;
        const std::size_t n = d.u.fix.size();
        const double rho = m.corr.rho(m.scalars[d.x].name, m.scalars[d.y].name);
        o.gu.assign(nodes_.size() * n, T(0.0)), o.gv = o.gu, o.guv = o.gu, o.bu.assign(n, T(0.0)), o.bv = o.bu;
        const auto &sx = sigma[d.x], &sy = sigma[d.y];
        for (std::size_t i = 0; i < nodes_.size() && nodes_[i] < d.u.fix.back().day; ++i) {
            T uu(0.0), vv(0.0), uv(0.0);
            int from = nodes_[i];
            for (std::size_t j = 0; j < n; ++j) {
                const int day = d.u.fix[j].day;
                if (day <= from) continue;
                joint_pieces(m, d.x, d.y, from, day, [&](std::size_t a, std::size_t b, double tau) {
                    uu += sx[a] * sx[a] * tau, vv += sy[b] * sy[b] * tau, uv += sx[a] * sy[b] * (rho * tau);
                });
                from = day;
                auto put = [&](std::vector<T>& g, const T& v, std::size_t ch) { g[i * n + j] = minus_one(rates ? T((v + (*rates)[covs_[d.cov].at(ch, i, j)]) * d.vs) : T(v * d.vs)); };
                put(o.gu, uu, 0), put(o.gv, vv, 1), put(o.guv, uv, 2);
            }
        }
        for (std::size_t j = 0; j < n; ++j) {
            const auto& q = d.u.fix[j];
            if (q.a == q.b) continue;
            const T &a = simulated[d.x][seg_at_[d.x * nodes_.size() + q.a]], &b = simulated[d.y][seg_at_[d.y * nodes_.size() + q.a]];
            o.bu[j] = a * a * q.var, o.bv[j] = b * b * q.var;
        }
        return o;
    }

    std::size_t ratio_per(const GenericFlow& f) const { return mkt_.scalar(f.per); }
    // Fluxo sobre a razão de dois ativos. Devolve a data do último fixing
    template <class AddLog>
    double compile_ratio(const GenericFlow& f, const std::string& id, Flow& o, AddLog&& add_log, bool store) {
        auto bad = [&](const char* m) { return std::invalid_argument("Trade " + id + ": razao " + m); };
        if (f.scalar.empty() || f.t_reset || f.reset_fixing || f.floating_strike || (!f.average.empty() && (f.t_fix || f.fixing))) throw bad("so com t_fix ou media, sem reset nem strike flutuante");
        const std::size_t x = mkt_.scalar(f.scalar), y = ratio_per(f);
        const auto &sx = mkt_.scalars[x], &sy = mkt_.scalars[y];
        if (sx.jumps_with != sy.name || !sx.drift.rate_differential || !sy.drift.rate_differential || dom_[x] != num_ || dom_[y] != num_)
            throw bad("pede os dois ativos em RateDifferential contra o numerario, e o primeiro saltando com o segundo");
        if (f.option && !(f.strike > 0.0)) throw bad("com opcao pede strike > 0");
        std::vector<AverageFixing> pts = f.average;
        if (pts.empty()) pts.push_back({f.t_fix.value_or(f.t_pay), 1.0, f.fixing});
        RatioFlow r;
        r.x = static_cast<std::uint32_t>(x), r.y = static_cast<std::uint32_t>(y), r.vs = o.vs;
        const int pay = to_day(f.t_pay, id), end = to_day(pts.back().t, id);
        int before = std::numeric_limits<int>::min();
        const double sign = f.call ? 1.0 : -1.0;
        for (const auto& q : pts) {
            const int d = to_day(q.t, id);
            if (d <= before || d > pay || !(q.weight > 0.0)) throw bad("com fixing fora de ordem, depois do pagamento ou com peso <= 0");
            before = d;
            if (q.value.has_value() != (d <= 0)) {
                if (d <= 0) throw bad("com fixing passado sem valor");
                throw bad("com valor para um dia futuro");
            }
            if (d <= 0) {
                r.known += q.weight * *q.value;
                continue;
            }
            RatioFlow::Fix k;
            k.day = d, k.w = q.weight;
            const auto it = std::lower_bound(nodes_.begin(), nodes_.end(), d);
            k.b = static_cast<std::uint32_t>(it - nodes_.begin()), k.a = *it == d ? k.b : k.b - 1;
            if (k.a != k.b) k.u = double(d - nodes_[k.a]) / (nodes_[k.b] - nodes_[k.a]);
            const int m0 = (d - 1) / kDaysPerBucket * kDaysPerBucket;
            const std::uint32_t left = node_of_day_[m0];
            if (r.spans.empty() || r.spans.back().left != left) r.spans.push_back({left, node_of_day_[std::min(m0 + kDaysPerBucket, end)], kNone, kNone});
            k.span = static_cast<std::uint32_t>(r.spans.size() - 1);
            r.fix.push_back(k);
        }
        if (end <= 0) {  // tudo fixado: fluxo fixo
            if (f.ratio_fx != RatioFx::Fixed && !f.per_fixing) throw bad("com o cambio final passado sem valor");
            const double X = f.ratio_fx == RatioFx::Fixed ? 1.0 : *f.per_fixing;
            auto pay_off = [&](double v) { return f.option ? std::max(sign * (v - f.strike), 0.0) : v; };
            o.a *= f.ratio_fx == RatioFx::Inside ? pay_off(r.known * X) : X * pay_off(r.known);
            return pts.back().t;
        }
        const std::uint32_t last = node_of_day_[end];
        if (last == kNone) throw bad("com fixing fora da grade: use event_nodes");
        o.kind = FlowKind::Ratio, o.option = f.option, o.strike = f.strike, o.w = sign, o.rfx = f.ratio_fx, o.x = r.x;
        auto with_fx = [&](std::vector<LogTerm> q) {  // e^{D_T}, vezes X do último fixing
            q.push_back({1.0, o.pay, false});
            if (f.ratio_fx != RatioFx::Fixed) q.push_back({1.0, last, true, kNone, r.y}), q.push_back({-1.0, last, false});
            return add_log(o.pay, q);
        };
        if (f.ratio_fx != RatioFx::Fixed) r.base = with_fx({});
        for (auto& s : r.spans) {
            auto at = [&](std::uint32_t n) { return with_fx({{1.0, n, true, kNone, r.x}, {-1.0, n, true, kNone, r.y}}); };
            if (s.left > 0) s.l_log = at(s.left);
            s.r_log = at(s.right);
        }
        if (!store) return pts.back().t;
        const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_;
        o.ratio = static_cast<std::uint32_t>(ratios_.size());
        if (f.option) o.cov = r.cov = cov_of(FlowKind::Ratio, {r.x, r.y}, r.fix, r.fix.back().day);
        ratio_var_.push_back(ratio_var<double>(r, pm, vols_of(pm).sigma, vols_of(mkt_).sigma, r.cov == kNone ? nullptr : &covs_[r.cov].var));
        const auto& v = ratio_var_.back();
        auto fixed = [](const std::vector<double>& a) { return std::vector<aad::Number>(a.begin(), a.end()); };
        ratio_const_.push_back({fixed(v.vc), fixed(v.h), fixed(v.vx), fixed(v.bridge)});
        ratios_.push_back(std::move(r));
        return pts.back().t;
    }
    // f(faixa de x, faixa de y, anos) para cada pedaço dos dias (d0, d1]
    template <class F>
    static void joint_pieces(const GenericMarket& m, std::size_t x, std::size_t y, int d0, int d1, F&& f) {
        const auto &ex = m.scalars[x].vol_shape.edges, &ey = m.scalars[y].vol_shape.edges;
        auto edge = [](const std::vector<double>& e, std::size_t b) { return b < e.size() ? static_cast<int>(std::lround(12.0 * e[b])) * kDaysPerBucket : std::numeric_limits<int>::max(); };
        for (std::size_t a = 0, b = 0; d0 < d1;) {
            while (edge(ex, a) <= d0) ++a;
            while (edge(ey, b) <= d0) ++b;
            const int e = std::min({edge(ex, a), edge(ey, b), d1});
            f(a, b, (e - d0) / double(kDaysPerYear));
            d0 = e;
        }
    }
    template <class T>
    RatioVar<T> ratio_var(const RatioFlow& r, const GenericMarket& m, const std::vector<std::vector<T>>& sigma, const std::vector<std::vector<T>>& simulated, const std::vector<T>* rates) const {
        RatioVar<T> o;
        const std::size_t n = r.fix.size();
        const double rho = m.corr.rho(m.scalars[r.x].name, m.scalars[r.y].name);
        o.vc.assign(nodes_.size() * n, T(0.0)), o.h = o.vc, o.vx.assign(nodes_.size(), T(0.0)), o.bridge.assign(n, T(0.0));
        const auto &sx = sigma[r.x], &sy = sigma[r.y];
        for (std::size_t i = 0; i < nodes_.size() && nodes_[i] < r.fix.back().day; ++i) {
            T vc(0.0), h(0.0), vx(0.0);
            int from = nodes_[i];
            for (std::size_t j = 0; j < n; ++j) {
                if (r.fix[j].day <= from) continue;
                joint_pieces(m, r.x, r.y, from, r.fix[j].day, [&](std::size_t a, std::size_t b, double tau) {
                    const T cxy = sx[a] * sy[b] * rho, yy = sy[b] * sy[b];
                    vc += (sx[a] * sx[a] + yy - 2.0 * cxy) * tau;
                    h += (cxy - yy) * tau;
                    vx += yy * tau;
                });
                from = r.fix[j].day;
                o.vc[i * n + j] = vc * r.vs, o.h[i * n + j] = h * r.vs;
                if (rates) o.vc[i * n + j] += (*rates)[covs_[r.cov].at(0, i, j)] * r.vs, o.h[i * n + j] += (*rates)[covs_[r.cov].at(1, i, j)] * r.vs;
            }
            o.vx[i] = vx * r.vs;
            if (rates) o.vx[i] += (*rates)[covs_[r.cov].at(2, i, 0)] * r.vs;
        }
        const double real = mkt_.corr.rho(mkt_.scalars[r.x].name, mkt_.scalars[r.y].name);  // o passado do caminho: a vol que o simulou
        for (std::size_t j = 0; j < n; ++j) {
            const auto& q = r.fix[j];
            if (q.a == q.b) continue;
            const T &a = simulated[r.x][seg_at_[r.x * nodes_.size() + q.a]], &b = simulated[r.y][seg_at_[r.y * nodes_.size() + q.a]];
            o.bridge[j] = (a * a + b * b - 2.0 * real * (a * b)) * bridge_time(q);
        }
        return o;
    }
    double bridge_time(const RatioFlow::Fix& q) const { return (nodes_[q.b] - nodes_[q.a]) / double(kDaysPerYear) * q.u * (1.0 - q.u); }

    void compile_trades() {
        const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_;
        const VolState vol = vols_of(pm);
        fixing_at_.assign(nodes_.size(), {});
        std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> slot_id;  // (curva, nó), ordenado
        auto want = [&](std::size_t c, std::uint32_t n) { slot_id.try_emplace({static_cast<std::uint32_t>(c), n}, 0u); };
        for (int pass = 0; pass < 2; ++pass) {  // 0: descobre os slots; 1: monta os trades
            if (pass == 1) {
                slot_begin_.assign(mkt_.curves.size() + 1, 0);
                for (auto& [key, id] : slot_id) {
                    id = static_cast<std::uint32_t>(slots_.size());
                    const int d = nodes_[key.second];
                    slots_.push_back({key.first, key.second, static_cast<std::uint32_t>(d / kDaysPerBucket),
                                      (d % kDaysPerBucket) / double(kDaysPerYear)});
                    ++slot_begin_[key.first + 1];
                }
                for (std::size_t c = 0; c < mkt_.curves.size(); ++c) slot_begin_[c + 1] += slot_begin_[c];
            }
            auto slot = [&](std::size_t c, std::uint32_t n) { return slot_id.at({static_cast<std::uint32_t>(c), n}); };
            std::size_t k = 0;
            for (std::size_t n = 0; n < sets_.size(); ++n) {
                if (pass == 1) ns_begin_.push_back(static_cast<std::uint32_t>(k));
                for (std::size_t at = 0; at < sets_[n].trades.size(); ++at) {
                    const GenericTrade& t = sets_[n].trades[at];
                    const Role role = roles_[n][at];
                    auto phi = [&](std::size_t x, double T, std::optional<double> reset = {}) { return pass ? phi_index(n, role, t, x, T, reset) : kNone; };
                    TradeC tc;
                    tc.ns = static_cast<std::uint32_t>(n);
                    tc.group = trade_group_[k++];
                    std::vector<Flow> fl;
                    const std::size_t num = mkt_.curve(mkt_.numeraire);
                    auto fixed_flow = [&](std::uint32_t p, double a) {
                        if (a == 0.0) return;
                        Flow o;
                        o.pay = p;
                        o.a = a;
                        want(num, p);
                        if (pass == 1) o.s_pay = slot(num, p);
                        fl.push_back(o);
                    };
                    auto add_log = [&](std::uint32_t p, const std::vector<LogTerm>& raw, std::uint32_t x = kNone) -> std::uint32_t {
                        std::vector<LogTerm> terms;  // junta os iguais: Q_T - D_T + D_T = Q_T
                        for (LogTerm t : raw) {
                            if (t.index && t.x == kNone) t.x = x;
                            auto it = std::find_if(terms.begin(), terms.end(),
                                                   [&](const LogTerm& q) { return q.node == t.node && q.index == t.index && q.x == t.x; });
                            if (it == terms.end()) terms.push_back(t); else it->c += t.c;
                        }
                        std::erase_if(terms, [](const LogTerm& t) { return t.c == 0.0; });
                        for (auto& t : terms) {
                            const std::size_t c = t.index ? mkt_.curve(mkt_.scalars[t.x].drift.foreign) : num;
                            if (t.node == 0) continue;
                            want(c, t.node);
                            if (pass == 1) t.slot = slot(c, t.node);
                        }
                        if (pass == 0) return kNone;
                        auto K = log_convexity(pm, terms, vol);
                        logs_.push_back({std::move(terms), std::move(K), n_conv_, p});
                        n_conv_ += p;
                        return static_cast<std::uint32_t>(logs_.size() - 1);
                    };
                    auto log_flow = [&](std::uint32_t p, double a, const std::vector<LogTerm>& raw, std::uint32_t x = kNone) {
                        Flow o;
                        o.kind = FlowKind::Log;
                        o.pay = p;
                        o.a = a;
                        o.x = x;
                        want(num, p);
                        if (pass == 1) o.s_pay = slot(num, p);
                        o.log = add_log(p, raw, x);
                        fl.push_back(o);
                        tc.maturity = std::max(tc.maturity, p);
                    };
                    for (const auto& f : t.flows) {
                        if (to_day(f.t_pay, t.id) <= 0) continue;  // já liquidado
                        Flow o;
                        o.pay = node_for(f.t_pay, t.id);
                        o.a = f.amount;
                        if (!(f.vol_scale > 0.0)) throw std::invalid_argument("Trade " + t.id + ": vol_scale > 0");
                        o.vs = f.option ? f.vol_scale * f.vol_scale : 1.0;
                        const std::size_t c = mkt_.curve(f.curve);
                        want(c, o.pay);
                        if (pass == 1) o.s_pay = slot(c, o.pay);
                        if (!f.credit.empty() || f.cash) {
                            const bool fgn = !f.scalar.empty();
                            if (f.option || !f.per.empty() || !f.average.empty() || f.t_fix || f.fixing || f.t_reset || f.reset_fixing || f.barrier || f.lookback || f.american || (!f.credit.empty() && (f.cash || !t.reference || t.reference->curve != f.credit)))
                                throw std::invalid_argument("Trade " + t.id + ": fluxo de credito e fixo, de um trade com a mesma referencia");
                            if (fgn && (!mkt_.scalars[mkt_.scalar(f.scalar)].drift.rate_differential || mkt_.curve(mkt_.scalars[mkt_.scalar(f.scalar)].drift.dom) != num))
                                throw std::invalid_argument("Trade " + t.id + ": fluxo de credito pede cambio contra o numerario");
                            if (!f.cash && (mkt_.curve(mkt_.curves[mkt_.curve(f.credit)].credit_of) != c || c != (fgn ? mkt_.curve(mkt_.scalars[mkt_.scalar(f.scalar)].drift.foreign) : num)))
                                throw std::invalid_argument("Trade " + t.id + ": o desconto do fluxo de credito e a curva da moeda dele, a mesma da hazard");
                            o.kind = f.cash ? FlowKind::Cash : FlowKind::Credit;
                            if (fgn) o.x = static_cast<std::uint32_t>(mkt_.scalar(f.scalar)), o.phi = phi(o.x, f.t_pay);
                            if (!f.cash) {
                                if (f.t_alive > f.t_pay) throw std::invalid_argument("Trade " + t.id + ": t_alive <= t_pay");
                                o.fix = to_day(f.t_alive, t.id) > 0 ? node_for(f.t_alive, t.id) : 0;
                                const std::size_t h = mkt_.curve(f.credit);
                                if (o.fix) want(h, o.fix);
                                if (pass == 1 && o.fix) o.s_dom = slot(h, o.fix);
                            }
                            fl.push_back(o);
                            tc.maturity = std::max(tc.maturity, o.pay);
                            continue;
                        }
                        if (!f.per.empty()) {
                            if (c != num) throw std::invalid_argument("Trade " + t.id + ": razao pede desconto na curva do numerario");
                            if (f.ratio_fx == RatioFx::Daily) {
                                compile_daily(f, t.id, o, want, [&](std::size_t q, std::uint32_t m) { return pass ? slot(q, m) : kNone; }, pass == 1);
                                if (o.kind == FlowKind::Daily) o.phi = phi(ratio_per(f), f.average.back().t);
                                fl.push_back(o);
                                tc.maturity = std::max(tc.maturity, o.pay);
                                continue;
                            }
                            const double T = compile_ratio(f, t.id, o, add_log, pass == 1);
                            if (o.kind == FlowKind::Ratio && o.rfx != RatioFx::Fixed) o.phi = phi(ratio_per(f), T);
                            fl.push_back(o);
                            tc.maturity = std::max(tc.maturity, o.pay);
                            continue;
                        }
                        if (!f.average.empty()) {
                            compile_average(f, t.id, o, want, [&](std::size_t q, std::uint32_t m) { return pass ? slot(q, m) : kNone; }, pass == 1);
                            if (o.kind == FlowKind::Asian) o.phi = phi(o.x, f.t_fix.value_or(f.average.back().t));
                            fl.push_back(o);
                            tc.maturity = std::max(tc.maturity, o.pay);
                            continue;
                        }
                        const double tf = f.t_fix.value_or(f.t_pay);
                        std::optional<Barrier> bar = f.barrier;
                        if (f.american && (bar || f.lookback || !f.option || f.scalar.empty() || c != num || !mkt_.scalars[mkt_.scalar(f.scalar)].drift.rate_differential || mkt_.curve(mkt_.scalars[mkt_.scalar(f.scalar)].drift.dom) != num))
                            throw std::invalid_argument("Trade " + t.id + ": americana so em opcao simples de cambio ou de ativo com juro dos dois lados, paga na moeda do numerario");
                        const bool peak_max = f.call != f.floating_strike;
                        if (f.lookback) {
                            if (bar || !f.option || f.scalar.empty() || f.t_reset || f.reset_fixing || c != num || f.lookback->extreme < 0.0)
                                throw std::invalid_argument("Trade " + t.id + ": lookback so em opcao europeia sobre um ativo, sem barreira, paga na moeda do numerario");
                            if (to_day(tf, t.id) <= 0) {
                                if (!f.fixing || !(f.lookback->extreme > 0.0)) throw std::invalid_argument("Trade " + t.id + ": lookback ja fixada pede o fixing e o extremo observado");
                                const double s = peak_max ? 1.0 : -1.0, M = s * std::max(s * f.lookback->extreme, s * *f.fixing);
                                o.a *= std::max(s * (M - (f.floating_strike ? *f.fixing : f.strike)), 0.0);
                                fl.push_back(o);
                                tc.maturity = std::max(tc.maturity, o.pay);
                                continue;
                            }
                        } else if (f.floating_strike) throw std::invalid_argument("Trade " + t.id + ": strike flutuante so em media e lookback");
                        if (bar) {
                            if (!f.option || f.scalar.empty() || f.t_reset || f.reset_fixing || c != num || !(bar->level > 0.0))
                                throw std::invalid_argument("Trade " + t.id + ": barreira > 0, e so em opcao europeia sobre um ativo, paga na moeda do numerario");
                            if (to_day(tf, t.id) > 0) {
                                const double S0 = mkt_.scalars[mkt_.scalar(f.scalar)].S0;
                                bar->touched = bar->touched || (bar->up ? S0 >= bar->level : S0 <= bar->level);
                            }
                            if (bar->touched != bar->in && (bar->touched || to_day(tf, t.id) <= 0)) {  // morreu: um fluxo de zero, até o pagamento
                                fixed_flow(o.pay, 0.0);
                                continue;
                            }
                            if (bar->touched || to_day(tf, t.id) <= 0) bar.reset();  // virou a opção comum
                        }
                        if (f.t_reset || f.reset_fixing) {
                            const double tr = f.t_reset.value_or(0.0);
                            if (f.option || f.scalar.empty() || c != num)
                                throw std::invalid_argument("Trade " + t.id + ": reset pede ativo, sem opcao e na curva do numerario");
                            const std::size_t x = mkt_.scalar(f.scalar);
                            const auto& dr = mkt_.scalars[x].drift;
                            if (!dr.rate_differential || mkt_.curve(dr.dom) != num)
                                throw std::invalid_argument("Trade " + t.id + ": reset pede RateDifferential contra o numerario");
                            if (tr > tf || tf > f.t_pay) throw std::invalid_argument("Trade " + t.id + ": t_reset <= t_fix <= t_pay");
                            std::vector<LogTerm> q{{1.0, o.pay, false}};
                            if (to_day(tr, t.id) <= 0) {
                                if (!f.reset_fixing) throw std::invalid_argument("Trade " + t.id + ": reset passado sem valor");
                                o.a /= *f.reset_fixing;
                            } else {
                                const std::uint32_t s = node_for(tr, t.id);
                                q.push_back({-1.0, s, true}), q.push_back({1.0, s, false});
                            }
                            if (to_day(tf, t.id) <= 0) {  // as duas pontas conhecidas: fluxo fixo
                                if (!f.fixing) throw std::invalid_argument("Trade " + t.id + ": fixing passado sem valor");
                                fixed_flow(o.pay, o.a * *f.fixing);
                                tc.maturity = std::max(tc.maturity, o.pay);
                                continue;
                            }
                            const std::uint32_t u = node_for(tf, t.id);
                            q.push_back({1.0, u, true}), q.push_back({-1.0, u, false});
                            log_flow(o.pay, o.a, q, static_cast<std::uint32_t>(x));
                            fl.back().phi = phi(x, tf, to_day(tr, t.id) <= 0 ? std::nullopt : std::optional<double>(tr));
                            continue;
                        }
                        if (f.scalar.empty()) {
                            if (f.option) throw std::invalid_argument("Trade " + t.id + ": opcao sem ativo");
                        } else if (to_day(tf, t.id) <= 0) {  // fixing passado: vira fluxo fixo
                            if (!f.fixing) throw std::invalid_argument("Trade " + t.id + ": fixing passado sem valor");
                            o.a *= f.option ? std::max((f.call ? 1.0 : -1.0) * (*f.fixing - f.strike), 0.0) : *f.fixing;
                        } else {
                            const std::size_t x = mkt_.scalar(f.scalar);
                            const auto& sc = mkt_.scalars[x];
                            o.kind = f.option ? FlowKind::Option : FlowKind::Scalar;
                            o.x = static_cast<std::uint32_t>(x);
                            o.fix = node_for(tf, t.id);
                            o.phi = phi(x, tf);
                            if (o.fix > o.pay) throw std::invalid_argument("Trade " + t.id + ": fixing depois do pagamento");
                            o.strike = f.strike;
                            o.w = f.call ? 1.0 : -1.0;
                            o.mu = sc.drift.mu;
                            o.fx = sc.drift.rate_differential;
                            if (bar) {
                                o.level = bar->level;
                                if (pass == 1) {
                                    o.bar = static_cast<std::uint32_t>(barriers_.size());
                                    barriers_.push_back({o.x, o.fix, std::log(bar->level), bar->up, bar->in, bar->daily});
                                }
                            }
                            if (f.american && pass == 1) {
                                o.bar = static_cast<std::uint32_t>(barriers_.size());
                                barriers_.push_back({o.x, o.fix, 0.0, f.call, false, true, true, f.strike});  // decide-se uma vez por dia
                            }
                            if (f.lookback) {
                                o.phi0 = pass ? phi_index(n, role, t, x, tf, {}, true) : kNone;
                                if (pass == 1) {
                                    o.look = static_cast<std::uint32_t>(lookbacks_.size());
                                    lookbacks_.push_back({o.x, o.fix, peak_max, f.floating_strike, f.lookback->daily, f.lookback->extreme});
                                }
                            }
                            if (f.option && !(sc.vol > 0.0 && (f.strike > 0.0 || (f.lookback && f.floating_strike))))
                                throw std::invalid_argument("Trade " + t.id + ": opcao pede vol > 0 e strike > 0");
                            if (o.fx) {
                                const std::size_t d = mkt_.curve(sc.drift.dom), g = mkt_.curve(sc.drift.foreign);
                                want(d, o.fix), want(g, o.fix);
                                if (pass == 1) o.s_dom = slot(d, o.fix), o.s_for = slot(g, o.fix);
                                if (pass == 1 && c == num && o.fix < o.pay) o.lag = cov_for(FlowKind::Scalar, {o.x}, {nodes_[o.fix]}, {1.0}, nodes_[o.pay]);
                                if (pass == 1 && f.option && !f.lookback && cfg_.option_rate_vol &&  // o extremo é do câmbio à vista, que não leva a vol dos juros do termo
                                    mkt_.base_of(d) == num) {
                                    ForwardVar q{o.x, o.fix, forward_variance(pm, o.x, o.fix, vol), n_conv_};
                                    n_conv_ += o.fix;
                                    o.fwd = static_cast<std::uint32_t>(forwards_.size());
                                    forwards_.push_back(std::move(q));
                                }
                            }
                        }
                        fl.push_back(o);
                        tc.maturity = std::max(tc.maturity, o.pay);
                    }
                    std::vector<CdiLeg> legs;
                    for (const auto& l : t.cdi) {
                        compile_cdi(l, t.id, legs, fixed_flow, log_flow);
                        for (double d : l.pay_dates)
                            if (to_day(d, t.id) > 0) tc.maturity = std::max(tc.maturity, node_for(d, t.id));
                    }
                    std::vector<FloatFlow> rates;
                    for (const auto& l : t.floats)
                        compile_float(l, t.id, rates, want, [&](std::size_t c, std::uint32_t n) { return pass ? slot(c, n) : kNone; });
                    for (const auto& r : rates) tc.maturity = std::max(tc.maturity, r.pay);
                    if (pass == 0) continue;
                    for (auto& r : rates)
                        if (r.x != kNone) r.phi = phi(r.x, node_time(r.pay));
                    tc.r0 = static_cast<std::uint32_t>(floats_.size());
                    for (const auto& r : rates) {
                        if (r.fix != kNone && r.a != 0.0) fixing_at_[r.fix].push_back(static_cast<std::uint32_t>(floats_.size()));
                        floats_.push_back(r);
                    }
                    tc.r1 = static_cast<std::uint32_t>(floats_.size());
                    std::stable_sort(fl.begin(), fl.end(), [](const Flow& a, const Flow& b) { return a.pay < b.pay; });
                    tc.f0 = static_cast<std::uint32_t>(flows_.size());
                    flows_.insert(flows_.end(), fl.begin(), fl.end());
                    tc.f1 = static_cast<std::uint32_t>(flows_.size());
                    tc.l0 = static_cast<std::uint32_t>(legs_.size());
                    for (auto& l : legs) legs_.push_back(std::move(l));
                    tc.l1 = static_cast<std::uint32_t>(legs_.size());
                    if (t.extinguisher) {
                        tc.alive = static_cast<std::uint32_t>(alive_.size());
                        for (std::uint32_t i = 0; i < nodes_.size(); ++i) alive_.push_back(std::exp(t.extinguisher->hazard.integral(node_time(i))));
                        if (!(alive_.back() < 1e200)) throw std::invalid_argument("Trade " + t.id + ": extinguisher com hazard alta demais");
                    }
                    tc.share = role.share;
                    trades_.push_back(tc);
                }
            }
        }
        ns_begin_.push_back(static_cast<std::uint32_t>(trades_.size()));
    }

    void compile_weights() {
        t_.clear();
        for (std::uint32_t n : expo_) t_.push_back(node_time(n));
        t_.push_back(nodes_.back() / double(kDaysPerYear));
        n_fund_ = cfg_.funding == FundingScope::Portfolio ? 1 : sets_.size();
        XvaCurves c = xva_curves();
        c.hazard.clear(), c.lgd.clear();
        for (const auto& s : sets_) c.hazard.push_back(s.hazard), c.lgd.push_back(s.lgd);
        wt_ = xva_weights(t_, c);
        compile_worlds();
    }

    // ===========================================================================
    //  Simulação (T = double ou aad::Number: só a soma do incremento vai para a fita)
    // ===========================================================================
    template <class T>
    void draw(Work<T>& w, std::size_t scenario) const {
        const std::size_t path = cfg_.antithetic ? scenario / 2 : scenario;
        if (cfg_.stable_draws)
            stable_normals(path, w.z);
        else
            PathRng(cfg_.seed).gaussians(path, w.z);
        if (cfg_.antithetic && scenario % 2)
            for (double& x : w.z) x = -x;
        if (w.lnU.empty()) return;
        // Um por passo, preso ao dia em que o passo começa e igual nos dois cenários do par: não mexe nos outros sorteios
        const std::size_t steps = nodes_.size() - 1, C = 2 * mkt_.scalars.size();
        std::vector<double> e(C);
        for (std::size_t i = 0; i < steps; ++i) {
            PathRng(cfg_.seed + 0x9E3779B97F4A7C15ull * ((1ull << 33) + static_cast<std::uint64_t>(nodes_[i]))).gaussians(path, e);
            for (std::size_t c = 0; c < C; ++c) w.lnU[c * steps + i] = std::log(aad::normal_cdf(e[c]));
        }
    }

    // z[fator][passo] já correlacionado. O browniano do cenário é uma função fixa dos dias: o choque de
    // cada mês tem a sua sequência, e os dias do meio saem por ponte browniana numa árvore binária fixa
    // (0-21, 11, 6, 16, ...; o 11 é o nó do MPOR de 10 dias). A grade só escolhe em que dias olhar, então mudar a grade não o altera.
    void stable_normals(std::size_t path, std::vector<double>& z) const {
        constexpr int D = kDaysPerBucket;
        const std::size_t steps = nodes_.size() - 1, F = n_draw_;
        std::vector<double> e(n_all_), B((D + 1) * F);  // B[dia do mês][fator], em unidades de dia^(1/2)
        std::array<bool, D + 1> have{};
        auto add_normals = [&](std::uint64_t stream, double sd, double* out) {
            PathRng(cfg_.seed + 0x9E3779B97F4A7C15ull * (stream + 1)).gaussians(path, e);
            for (std::size_t a = 0; a < F; ++a) {
                const double* l = &Lall_[in_all_[a] * n_all_];
                double s = 0.0;
                for (std::size_t b = 0; b <= in_all_[a]; ++b) s += l[b] * e[b];
                out[a] += sd * s;
            }
        };
        for (std::size_t i = 0; i < steps;) {
            const int start = nodes_[i];  // começo de mês: sempre é um nó
            std::fill(B.begin(), B.end(), 0.0);
            have.fill(false);
            have[0] = have[D] = true;
            add_normals(static_cast<std::uint64_t>(start / D), std::sqrt(double(D)), &B[D * F]);
            for (; i < steps && nodes_[i] < start + D; ++i) {
                const int from = nodes_[i] - start, to = nodes_[i + 1] - start;
                for (int lo = 0, hi = D; !have[to];) {
                    const int mid = (lo + hi + 1) / 2;
                    if (!have[mid]) {
                        const double u = double(mid - lo) / (hi - lo);
                        for (std::size_t a = 0; a < F; ++a) B[mid * F + a] = (1.0 - u) * B[lo * F + a] + u * B[hi * F + a];
                        add_normals((1ull << 32) + static_cast<std::uint64_t>(start + mid), std::sqrt((mid - lo) * (1.0 - u)), &B[mid * F]);
                        have[mid] = true;
                    }
                    (to < mid ? hi : lo) = mid;
                }
                const double sdt = std::sqrt(double(to - from));
                for (std::size_t a = 0; a < F; ++a) z[a * steps + i] = (B[to * F + a] - B[from * F + a]) / sdt;
            }
        }
    }

    void start(Work<double>& w, const State& s) const {
        for (std::size_t c = 0; c < mkt_.curves.size(); ++c) {
            if (!curve_on_[c]) continue;
            auto& dst = mkt_.curves[c].derived() ? w.spread[c] : w.f[c];
            dst.assign(s.curve[c].begin(), s.curve[c].begin() + static_cast<std::ptrdiff_t>(Mact_));
        }
        for (std::size_t x = 0; x < mkt_.scalars.size(); ++x)
            if (scalar_on_[x]) w.lnS[x] = std::log(s.scalar[x]);
        reset(w);
    }
    template <class T>
    void reset(Work<T>& w) const {
        w.lnB[0] = T(0.0);
        for (std::size_t p = 0; p < proj_.size(); ++p) w.lnBp[p * nodes_.size()] = T(0.0);
        for (std::size_t x = 0; x < mkt_.scalars.size(); ++x)
            if (scalar_on_[x]) w.S[x * nodes_.size()] = aad::exp(w.lnS[x]);
        for (std::size_t b = 0; b < lookbacks_.size(); ++b) {
            const LookbackState& q = lookbacks_[b];
            const bool seen = q.extreme > 0.0 && q.side() * (std::log(q.extreme) - value_of(w.lnS[q.x])) > 0.0;
            w.peak[b * nodes_.size()] = seen ? T(std::log(q.extreme)) : w.lnS[q.x];
            w.peak_at[b * nodes_.size()] = seen ? kNone : 0;
        }
        for (std::size_t k = 0; k < trades_.size(); ++k) w.first[k] = trades_[k].f0;
    }

    template <class T>
    T short_rate(const Work<T>& w, std::size_t c, std::size_t b) const {
        if (!mkt_.curves[c].derived()) return w.f[c][b];
        return w.f[mkt_.base_of(c)][b] + w.spread[c][b];
    }

    template <class T>
    void shocks(Work<T>& w, std::size_t i) const {  // W = L z do passo i
        const std::size_t steps = nodes_.size() - 1;
        const double sdt = std::sqrt((nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear));
        for (std::size_t a = 0; a < n_draw_; ++a) {
            const double* l = &L_[a * n_draw_];
            double s = 0.0;
            for (std::size_t b = 0; b <= a; ++b) s += l[b] * w.z[b * steps + i];
            w.W[a] = s * sdt;
        }
    }
    // inc[d] = mu[d] dt + sum_k s[k][d] W_k, d = 1..n-1, da curva c
    template <class T>
    void increments(Work<T>& w, std::size_t c, std::size_t i, std::size_t n, double dt) const {
        const auto& cv = mkt_.curves[c];
        double* inc = w.inc.data();
        const double* mu = mu_[c].data() + mu_offset(c, i);
        for (std::size_t d = 1; d < n; ++d) inc[d] = mu[d] * dt;
        for (std::size_t k = 0; k < cv.vol.size(); ++k) {
            const double wk = w.W[fac_curve_[c] + k];
            const double* v = cv.vol[k].data();
            for (std::size_t d = 1; d < n; ++d) inc[d] += v[d] * wk;
        }
    }

    // nó i -> nó i + 1. Os dois estão no mesmo balde (os inícios de mês são nós).
    template <class T>
    void advance(Work<T>& w, std::size_t i) const {
        const double dt = (nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear);
        const std::size_t i0 = static_cast<std::size_t>(nodes_[i] / kDaysPerBucket);
        shocks(w, i);
        w.lnB[i + 1] = w.lnB[i] + w.f[num_][i0] * dt;
        for (std::size_t p = 0; p < proj_.size(); ++p) {
            T* b = &w.lnBp[p * nodes_.size() + i];
            b[1] = b[0] + short_rate(w, proj_[p], i0) * dt;
        }
        for (std::size_t x = 0; x < mkt_.scalars.size(); ++x) {
            if (!scalar_on_[x]) continue;
            const auto& sc = mkt_.scalars[x];
            const double sigma = step_sigma(x, i);
            T c((sc.drift.mu - 0.5 * sigma * sigma) * dt + sigma * w.W[fac_scalar_[x]]);
            if constexpr (std::is_same_v<T, aad::Number>)
                if (w.tv) {
                    const T& v = w.tv->vol.sigma[x][seg_at_[x * nodes_.size() + i]];
                    c = (sc.drift.mu - 0.5 * v * v) * dt + v * w.W[fac_scalar_[x]];
                }
            if (sc.drift.rate_differential && !sc.zero_drift)
                w.lnS[x] += (short_rate(w, dom_[x], i0) - short_rate(w, for_[x], i0)) * dt + c;
            else
                w.lnS[x] += c;
            w.S[x * nodes_.size() + i + 1] = aad::exp(w.lnS[x]);
        }
        for (std::size_t b = 0; b < lookbacks_.size(); ++b)
            if (i < lookbacks_[b].end) {
                const std::size_t at = b * nodes_.size() + i;
                const T here = peak_step(w, lookbacks_[b], i);
                const bool beats = lookbacks_[b].side() * (value_of(here) - value_of(w.peak[at])) > 0.0;
                w.peak[at + 1] = beats ? here : w.peak[at];
                w.peak_at[at + 1] = beats ? static_cast<std::uint32_t>(i + 1) : w.peak_at[at];
            }
        for (std::size_t b = 0; b < barriers_.size(); ++b)
            if (i < barriers_[b].end) {
                const T& before = w.alive[b * nodes_.size() + i];
                w.alive[b * nodes_.size() + i + 1] = value_of(before) > 0.0 ? T(before * no_touch_step(w, barriers_[b], i)) : T(0.0);
            }
        const std::size_t n = Mact_ - i0;
        for (std::size_t c = 0; c < mkt_.curves.size(); ++c) {
            if (!curve_on_[c] || mkt_.curves[c].derived()) continue;
            T* f = w.f[c].data() + i0;
            if constexpr (std::is_same_v<T, aad::Number>)
                if (w.tv) {
                    const std::size_t at = mu_offset(c, i);
                    for (std::size_t d = 1; d < n; ++d) {
                        T inc = w.tv->mu[c][at + d] * dt;
                        for (std::size_t k = 0; k < mkt_.curves[c].vol.size(); ++k)
                            inc += w.tv->vol.curve[c][k][d] * w.W[fac_curve_[c] + k];
                        f[d] = f[d] + inc;
                    }
                    continue;
                }
            increments(w, c, i, n, dt);
            const double* inc = w.inc.data();
            for (std::size_t d = 1; d < n; ++d) f[d] = f[d] + inc[d];
        }
    }

    // Fatores de desconto distintos em t_i: somas acumuladas 1x por curva, depois O(1) por título
    template <class T>
    void discount_factors(Work<T>& w, std::size_t i) const {
        const std::size_t i0 = static_cast<std::size_t>(nodes_[i] / kDaysPerBucket);
        const double th = (nodes_[i] % kDaysPerBucket) / double(kDaysPerYear), h = 1.0 / 12.0;
        for (std::size_t c = 0; c < mkt_.curves.size(); ++c) {
            std::size_t s = slot_begin_[c];
            const std::size_t e = slot_begin_[c + 1];
            while (s < e && slots_[s].node <= i) ++s;
            if (s == e) continue;
            const bool der = mkt_.curves[c].derived();
            const T* f = w.f[mkt_.base_of(c)].data();
            const T* sp = der ? w.spread[c].data() : nullptr;
            auto fw = [&](std::size_t j) -> T { return der ? f[j] + sp[j] : f[j]; };
            const std::size_t top = slots_[e - 1].bucket;
            w.cum[i0] = th > 0.0 ? -(fw(i0) * th) : T(0.0);  // int a partir de t_i, não do início do balde
            for (std::size_t j = i0; j < top; ++j) w.cum[j + 1] = w.cum[j] + fw(j) * h;
            for (; s < e; ++s) {
                const Slot& q = slots_[s];
                w.df[s] = q.theta > 0.0 ? aad::exp(-(w.cum[q.bucket] + fw(q.bucket) * q.theta))
                                        : aad::exp(-w.cum[q.bucket]);
            }
        }
    }

    // Probabilidade de não tocar entre os nós i e i + 1, dadas as duas pontas: 1 - exp( -2 a b / (sigma^2 dt) ), a e b as
    // distâncias em ln até a barreira. É exata: dentro do passo o câmbio é um browniano. grad: d/d ln S_i, d/d ln S_{i+1}, d/d sigma
    template <class T>
    T no_touch_step(const Work<T>& w, const BarrierState& q, std::size_t i, double* grad = nullptr) const {
        const T *S = &w.S[q.x * nodes_.size()];
        const double s = q.side(), dt = (nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear);
        const T sig = [&]() -> T {
            if constexpr (std::is_same_v<T, aad::Number>)
                if (w.tv) return w.tv->vol.sigma[q.x][seg_at_[q.x * nodes_.size() + i]];
            return T(step_sigma(q.x, i));
        }();
        const T shift = q.daily ? T(sig * barrier::kDailyShift) : T(0.0);
        auto level = [&](std::size_t n) { return q.american ? w.edge[(&q - barriers_.data()) * nodes_.size() + n] : T(q.lnH); };
        const T a = (level(i) - aad::log(S[i])) * s + shift, b = (level(i + 1) - aad::log(S[i + 1])) * s + shift;
        if (value_of(a) <= 0.0 || value_of(b) <= 0.0) return T(0.0);
        const T e = aad::exp(T(a * b * (-2.0 / dt) / (sig * sig)));
        if (grad) {
            const double k = 2.0 / (dt * value_of(sig) * value_of(sig)), A = value_of(a), B = value_of(b), E = value_of(e);
            grad[0] = -s * E * k * B, grad[1] = -s * E * k * A;
            grad[2] = E * k * ((q.daily ? barrier::kDailyShift : 0.0) * (A + B) - 2.0 * A * B / value_of(sig));
        }
        return 1.0 - e;
    }
    // A opção com barreira, ou a americana, em t_i, com P e F prontos. `sigma`: vol do ativo que apreça em t_i, para o deslocamento
    // do fixing diário. `spot`: a variância até o fixing só do ativo, sem a dos juros
    template <class T>
    T barrier_value(const Work<T>& w, const Flow& f, std::size_t i, const T& P, const T& F, const T& v, const T& sigma, const T& spot) const {
        const BarrierState& q = barriers_[f.bar];
        const T& alive = w.alive[f.bar * nodes_.size() + i];
        if (q.american) {  // o exercício paga com o mesmo atraso do vencimento
            if (value_of(alive) <= 0.0) return T(0.0);
            const T& fix = w.df[f.s_dom];
            return alive * P / fix * american::value<T>(aad::log(w.S[f.x * nodes_.size() + i]), aad::log(F), aad::log(fix), spot, v, f.strike, f.w) * f.a;
        }
        T out(0.0);
        if (value_of(alive) > 0.0) {
            const T lnH = std::log(f.level) + (q.daily ? T(sigma * (q.side() * barrier::kDailyShift)) : T(0.0));
            out = alive * barrier::alive_payoff<T>(aad::log(w.S[f.x * nodes_.size() + i]), aad::log(F), lnH, v, f.strike, f.w, q.up);
        }
        if (!q.in) return P * out * f.a;
        const T sd = aad::sqrt(v), d1 = aad::log(T(F / f.strike)) / sd + 0.5 * sd;
        return P * ((F * aad::normal_cdf(T(d1 * f.w)) - f.strike * aad::normal_cdf(T((d1 - sd) * f.w))) * f.w - out) * f.a;
    }
    // ln do extremo no passo i, sorteado da distribuição exata dadas as duas pontas (ponte browniana):
    //     máximo = ( a + b + sqrt( (a - b)^2 - 2 sigma^2 dt ln U ) ) / 2
    // Com fixing diário, encolhe pelo deslocamento de Broadie-Glasserman-Kou, sem ficar aquém das pontas. grad: a, b, sigma
    template <class T>
    T peak_step(const Work<T>& w, const LookbackState& q, std::size_t i, double* grad = nullptr) const {
        const T *S = &w.S[q.x * nodes_.size()];
        const double s = q.side(), dt = (nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear), lnU = w.lnU[(2 * q.x + (q.max ? 1 : 0)) * (nodes_.size() - 1) + i];
        const T sig = [&]() -> T {
            if constexpr (std::is_same_v<T, aad::Number>)
                if (w.tv) return w.tv->vol.sigma[q.x][seg_at_[q.x * nodes_.size() + i]];
            return T(step_sigma(q.x, i));
        }();
        const T a = aad::log(S[i]), b = aad::log(S[i + 1]);
        const bool last = s * (value_of(b) - value_of(a)) > 0.0;
        if (grad) grad[0] = last ? 0.0 : 1.0, grad[1] = last ? 1.0 : 0.0, grad[2] = 0.0;
        if (q.daily && nodes_[i + 1] - nodes_[i] == 1) return last ? b : a;
        const T d = a - b, root = aad::sqrt(T(d * d - sig * sig * (2.0 * dt * lnU)));
        T m = (a + b + root * s) * 0.5;
        if (q.daily) {
            m = m - sig * (s * barrier::kDailyShift);
            if (s * (value_of(m) - value_of(last ? b : a)) <= 0.0) return last ? b : a;
        }
        if (grad) {
            const double k = s * value_of(d) / value_of(root);
            grad[0] = 0.5 * (1.0 + k), grad[1] = 0.5 * (1.0 - k);
            grad[2] = -s * dt * lnU * value_of(sig) / value_of(root) - (q.daily ? s * barrier::kDailyShift : 0.0);
        }
        return m;
    }
    // ln do extremo que vale para o fluxo f no nó i, na escala do câmbio simulado
    template <class T>
    T peak_of(const Work<T>& w, const Flow& f, std::size_t i) const {
        const std::size_t at = f.look * nodes_.size() + i;
        if (f.phi == kNone) return w.peak[at];
        const std::uint32_t j = w.peak_at[at];
        const double seen = f.phi0 == kNone || j == kNone ? 1.0 : phi_[f.phi0 + j];
        return w.peak[at] + std::log(seen / phi_[f.phi + i]);
    }
    // Quem manda no extremo: 0 o guardado, 1 o câmbio do nó (um salto pode tê-lo levado além), 2 o strike
    int peak_wins(double lnM, double lnS, const Flow& f, const LookbackState& q) const {
        const double s = q.side(), a = s * lnM, b = s * lnS;
        if (!q.floating && s * std::log(f.strike) >= std::max(a, b)) return 2;
        return b > a ? 1 : 0;
    }
    template <class T>
    T lookback_value(const Work<T>& w, const Flow& f, std::size_t i, const T& P, const T& F, const T& v, const T& sigma) const {
        const LookbackState& q = lookbacks_[f.look];
        const double s = q.side();
        const T lnM = peak_of(w, f, i), lnS = aad::log(w.S[f.x * nodes_.size() + i]);
        const int who = peak_wins(value_of(lnM), value_of(lnS), f, q);
        const T lnL = who == 2 ? T(std::log(f.strike)) : who == 1 ? lnS : lnM;
        const T shift = q.daily ? T(sigma * (s * barrier::kDailyShift)) : T(0.0);
        const T more = lookback::beyond<T>(lnS, aad::log(F), T(lnL + shift), v, s) * aad::exp(T(-shift));
        const T known = who == 2 ? T(0.0) : q.floating ? T(aad::exp(lnL) - F) : T(aad::exp(lnL) - f.strike);
        return P * (known * s + more) * f.a;
    }
    // Depois do fixing: tudo conhecido
    template <class T>
    T lookback_known(const Work<T>& w, const Flow& f) const {
        const LookbackState& q = lookbacks_[f.look];
        const T& S = w.S[f.x * nodes_.size() + f.fix];
        const T lnM = peak_of(w, f, f.fix);
        const int who = peak_wins(value_of(lnM), std::log(value_of(S)), f, q);
        if (who == 2 || (who == 1 && q.floating)) return T(0.0);
        return ((who == 1 ? S : T(aad::exp(lnM))) - (q.floating ? S : T(f.strike))) * q.side();
    }
    // Fronteira de exercício das americanas em cada nó, com a curva e as vols de HOJE, igual em todos os cenários. Exercer um
    // pouco fora do ponto ótimo muda o preço só em segunda ordem. O CVA muda em primeira: exercer antes encurta a exposição.
    // Por isso ela é refeita em cada bump, e o adjunto a carrega (Acc::edge). rate(c, j): forward do balde j; var(x, d0, d1)
    template <class T, class Rate, class Var>
    std::vector<T> exercise_edges(Rate&& rate, Var&& var) const {
        std::vector<T> out(std::any_of(barriers_.begin(), barriers_.end(), [](const auto& q) { return q.american; }) ? barriers_.size() * nodes_.size() : 0, T(0.0));
        for (std::size_t b = 0; b < barriers_.size(); ++b) {
            const auto& q = barriers_[b];
            if (!q.american) continue;
            const Flow& f = flows_[q.flow];
            T lnP(0.0), lnQ(0.0);  // do nó i até o fixing
            for (std::uint32_t i = q.end; i-- > 0;) {
                const std::size_t j = static_cast<std::size_t>(nodes_[i] / kDaysPerBucket);  // os inícios de mês são nós
                const double dt = (nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear);
                lnP = lnP - rate(dom_[q.x], j) * dt, lnQ = lnQ - rate(for_[q.x], j) * dt;
                const T g = lnQ - lnP;
                const bool early = american::early(-value_of(lnP), value_of(g), f.w);
                const std::size_t at = b * nodes_.size();
                if (i + 1 == q.end) out[at + q.end] = early ? american::boundary_end<T>(g, lnP, q.K, f.w) : T(f.w * 1e3);
                out[at + i] = early ? american::boundary_of<T>(g, lnP, T(var(q.x, nodes_[i], nodes_[q.end]) * f.vs), q.K, f.w) : T(f.w * 1e3);
            }
        }
        return out;
    }
    std::vector<double> exercise_edges(const State& s) const {
        return exercise_edges<double>([&](std::size_t c, std::size_t j) { return s.curve[mkt_.base_of(c)][j] + (mkt_.curves[c].derived() ? s.curve[c][j] : 0.0); },
                                      [&](std::size_t x, int a, int b) { return price_variance(x, a, b); });
    }
    void compile_exercise() {
        for (std::uint32_t j = 0; j < flows_.size(); ++j)
            if (flows_[j].bar != kNone) barriers_[flows_[j].bar].flow = j;
        edge_ = exercise_edges(state());
    }
    // Adjunto da fronteira -> G_c(nó) = integral da forward de hoje até o nó, e vol por faixa
    void exercise_adjoint(const State& s, const std::vector<Vec>& bedge, std::vector<Vec>& G, std::vector<Vec>* bsig) const {
        using D = barrier::DualN<3>;
        const std::size_t N = nodes_.size();
        auto rate = [&](std::size_t c, std::size_t j) { return s.curve[mkt_.base_of(c)][j] + (mkt_.curves[c].derived() ? s.curve[c][j] : 0.0); };
        for (std::size_t b = 0; b < barriers_.size(); ++b) {
            const auto& q = barriers_[b];
            if (!q.american) continue;
            const Flow& f = flows_[q.flow];
            double lnP = 0.0, lnQ = 0.0;
            auto put = [&](std::uint32_t i, std::uint32_t at, const D& o) {
                const Vec& w = bedge[b * N + at];
                const double dP = o.d[1] - o.d[0], dQ = o.d[0];  // ln P = G(i) - G(fixing)
                axpy4(G[dom_[q.x] * N + i], w, dP), axpy4(G[dom_[q.x] * N + q.end], w, -dP);
                axpy4(G[for_[q.x] * N + i], w, dQ), axpy4(G[for_[q.x] * N + q.end], w, -dQ);
                if (bsig) vol_pieces(q.x, nodes_[i], nodes_[q.end], [&](std::size_t k, double tau) { axpy4((*bsig)[sig_begin_[q.x] + k], w, o.d[2] * f.vs * 2.0 * sg_[sig_begin_[q.x] + k] * tau); });
            };
            for (std::uint32_t i = q.end; i-- > 0;) {
                const std::size_t j = static_cast<std::size_t>(nodes_[i] / kDaysPerBucket);
                const double dt = (nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear);
                lnP -= rate(dom_[q.x], j) * dt, lnQ -= rate(for_[q.x], j) * dt;
                if (!american::early(-lnP, lnQ - lnP, f.w)) continue;
                const D g = D::input(lnQ - lnP, 0), p = D::input(lnP, 1), v = D::input(variance(q.x, nodes_[i], nodes_[q.end]) * f.vs, 2);
                if (i + 1 == q.end) put(i, q.end, american::boundary_end<D>(g, p, q.K, f.w));
                put(i, i, american::boundary_of<D>(g, p, v, q.K, f.w));
            }
        }
    }
    double price_sigma(std::size_t x, std::size_t i) const {  // a vol do ativo que apreça, no passo i
        const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_;
        return !mkt_.pricing ? step_sigma(x, i) : pm.scalars[x].sigma(pm.scalars[x].vol_steps() == 1 ? 0 : pm.scalars[x].vol_shape.bucket(node_time(i)));
    }

    // ---- o kernel de preço: V_k(t_i), em moeda de t_i -----------------------------
    template <class T>
    T forward_of(const Work<T>& w, const Flow& f, std::size_t i) const {
        const T& s = w.S[f.x * nodes_.size() + i];
        if (f.fx && f.lag != kNone) return s * w.df[f.s_for] / w.df[f.s_dom] * lag_factor(w, f.lag, i, 0);
        if (f.fx) return s * w.df[f.s_for] / w.df[f.s_dom];
        return f.mu == 0.0 ? s : s * std::exp(f.mu * (node_time(f.fix) - node_time(i)));
    }

    template <class T>
    T log_value(const Work<T>& w, const Flow& f, std::size_t i) const {
        return aad::exp(log_exponent(w, f.log, i)) * f.a;
    }
    template <class T>
    T log_exponent(const Work<T>& w, std::uint32_t at, std::size_t i) const {
        const LogFlow& l = logs_[at];
        T e(l.K[i]);
        if constexpr (std::is_same_v<T, aad::Number>)
            if (w.tv) e = w.tv->K[at][i];
        for (const auto& t : l.terms) {
            const std::size_t n = std::min<std::size_t>(i, t.node);
            if (t.index) e += aad::log(w.S[t.x * nodes_.size() + n]) * t.c;
            e += (i < t.node ? T(aad::log(w.df[t.slot])) : T(w.lnB[i] - w.lnB[t.node])) * t.c;
        }
        return e;
    }

    static double minus_one(double x) { return std::expm1(x); }
    static aad::Number minus_one(const aad::Number& x) { return aad::exp(x) - 1.0; }
    // Preço de um fluxo Ratio e, se `g` não for nulo, as derivadas dele. Tudo em valores descontados:
    //   B = E[e^{D_T} X],  p_j = peso E[e^{D_T} c_j X],  R = o que já fixou
    //   Fixed, Outside   Black( sum p, (K - R) B )              var = ln(1 + Q / M^2)
    //   Inside           Black( R B + sum p, K P )              segundo momento com h_j = cov(ln c_j, ln X)
    struct RatioGrad {
        double dR = 0.0, dB = 0.0, dP = 0.0, dvx = 0.0;
        std::vector<double> p, dp, dvc, dh;  // dp: em ln p_j
    };
    template <class T>
    T ratio_past(const Work<T>& w, const RatioFlow& r, const RatioVar<T>& v, std::size_t j) const {
        const auto& q = r.fix[j];
        const T *C = &w.S[r.x * nodes_.size()], *X = &w.S[r.y * nodes_.size()];
        if (q.a == q.b) return C[q.a] / X[q.a] * q.w;
        return aad::exp(aad::log(T(C[q.a] / X[q.a])) * (1.0 - q.u) + aad::log(T(C[q.b] / X[q.b])) * q.u + 0.5 * v.bridge[j]) * q.w;
    }
    template <class T>
    T ratio_value(Work<T>& w, const Flow& f, std::size_t i, const RatioVar<T>& v, RatioGrad* g = nullptr) const {
        const RatioFlow& r = ratios_[f.ratio];
        const std::size_t n = r.fix.size(), N = nodes_.size();
        const int now = nodes_[i];
        const T& P = w.df[f.s_pay];
        const T B = f.rfx == RatioFx::Fixed ? T(P) : T(aad::exp(log_exponent(w, r.base, i)));
        T R(r.known);
        std::size_t j0 = 0;
        for (; j0 < n && r.fix[j0].day <= now; ++j0) R += ratio_past(w, r, v, j0);
        const bool inside = f.rfx == RatioFx::Inside;
        if (g) g->p.assign(n, 0.0), g->dp.assign(n, 0.0), g->dvc.assign(n, 0.0), g->dh.assign(n, 0.0), g->dR = g->dB = g->dP = g->dvx = 0.0;
        w.avg.resize(2 * n);
        T M(0.0), lnL(0.0), slope(0.0);
        int day0 = 0;
        for (std::size_t j = j0; j < n; ++j) {
            const auto& q = r.fix[j];
            if (j == j0 || q.span != r.fix[j - 1].span) {
                const auto& s = r.spans[q.span];
                const bool in = s.left <= i;
                day0 = in ? now : nodes_[s.left];
                lnL = in ? T(aad::log(T(w.S[r.x * N + i] / w.S[r.y * N + i] * B))) : log_exponent(w, s.l_log, i);
                slope = (log_exponent(w, s.r_log, i) - lnL) / double(nodes_[s.right] - day0);
            }
            w.avg[j] = aad::exp(lnL + slope * double(q.day - day0)) * q.w;
            M += w.avg[j];
            if (g) g->p[j] = value_of(w.avg[j]);
        }
        const T F = R * B + M;
        if (!f.option) {
            if (g) g->dR = f.a * value_of(B), g->dB = f.a * value_of(R), std::fill(g->dp.begin() + static_cast<std::ptrdiff_t>(j0), g->dp.end(), f.a);
        } else {
            const T Kp = f.strike * (inside ? P : B);
            auto intrinsic = [&]() -> T {
                const T pay = (F - Kp) * f.w;
                if (g && value_of(pay) > 0.0) {
                    const double a = f.a * f.w;
                    g->dR = a * value_of(B), g->dB = a * (value_of(R) - (inside ? 0.0 : f.strike)), g->dP = inside ? -a * f.strike : 0.0;
                    std::fill(g->dp.begin() + static_cast<std::ptrdiff_t>(j0), g->dp.end(), a);
                }
                return aad::positive_part(pay) * f.a;
            };
            if (j0 == n) return intrinsic();
            const T K = inside ? Kp : T((f.strike - R) * B), Y = inside ? F : M;
            if (value_of(K) <= 0.0) return intrinsic();  // o que fixou já passou do strike
            // segundo momento: q_j = p_j e^{h_j} (Inside) ou p_j;  sum_jk q_j q_k e^{vc_min(j,k)}
            const T *vc = &v.vc[i * n], *h = &v.h[i * n];
            T* q = &w.avg[n];
            T sum(0.0), S(0.0), ex(1.0);
            for (std::size_t j = n; j-- > j0;) {
                q[j] = inside ? T(w.avg[j] * aad::exp(h[j])) : T(w.avg[j]);
                S += q[j] * (q[j] + 2.0 * sum) * (inside ? T(aad::exp(vc[j])) : minus_one(vc[j]));
                sum += q[j];
            }
            const T rb = R * B;
            T var(0.0), S2(0.0);
            if (inside) {
                ex = aad::exp(v.vx[i]);
                S2 = ex * (rb * rb + 2.0 * rb * sum + S);
                var = aad::log(T(S2 / (Y * Y)));
            } else {
                var = aad::log(T(1.0 + S / (Y * Y)));
            }
            if (value_of(var) <= 1e-14) return intrinsic();
            const T sd = aad::sqrt(var), d1 = aad::log(T(Y / K)) / sd + 0.5 * sd;
            const T N1 = aad::normal_cdf(T(d1 * f.w)), N2 = aad::normal_cdf(T((d1 - sd) * f.w));
            const T V = (Y * N1 - K * N2) * (f.a * f.w);
            if (g) {
                const double y = value_of(Y), a = f.a * f.w, dY0 = a * value_of(N1), dK = -a * value_of(N2), d = value_of(d1);
                const double dvar = f.a * y * std::exp(-0.5 * d * d) * 0.3989422804014327 / (2.0 * value_of(sd));
                const double s = value_of(S), e = value_of(ex), rB = value_of(rb), all = value_of(sum);
                const double dS = inside ? dvar * e / value_of(S2) : dvar / (y * y + s);  // dV / dS
                const double dY = dY0 + dvar * (inside ? -2.0 / y : -2.0 * s / (y * (y * y + s)));
                const double drb = inside ? dY + dS * 2.0 * (rB + all) : 0.0;
                g->dR = inside ? drb * value_of(B) : -dK * value_of(B);
                g->dB = inside ? drb * value_of(R) : dK * (f.strike - value_of(R));
                g->dP = inside ? dK * f.strike : 0.0;
                g->dvx = inside ? dvar : 0.0;
                double tail = all, head = 0.0;
                for (std::size_t j = j0; j < n; ++j) {
                    const double qj = value_of(q[j]), em = inside ? std::exp(value_of(vc[j])) : std::expm1(value_of(vc[j]));
                    const double lnq = qj * dS * 2.0 * ((inside ? rB : 0.0) + em * tail + head);
                    tail -= qj, head += em * qj;
                    g->dp[j] = dY + lnq / g->p[j];
                    if (inside) g->dh[j] = lnq;
                    g->dvc[j] = dS * qj * (qj + 2.0 * tail) * (inside ? em : em + 1.0);
                }
            }
            return V;
        }
        return F * f.a;
    }
    // Reverso: log_scatter(índice em logs_, dV/d ln), dlnP, dlnS e dvol(ativo, faixa, valor)
    template <class LogScatter, class DlnP, class DlnS, class Dvol, class Dcov>
    void scatter_ratio(Work<double>& w, const Flow& f, std::size_t i, bool vega, LogScatter&& dlog, DlnP&& dlnP, DlnS&& dlnS, Dvol&& dvol, Dcov&& dcov) const {
        const RatioFlow& r = ratios_[f.ratio];
        const RatioVar<double>& v = ratio_var_[f.ratio];
        thread_local RatioGrad g;
        ratio_value(w, f, i, v, &g);
        const std::size_t n = r.fix.size(), N = nodes_.size();
        const int now = nodes_[i];
        const double P = w.df[f.s_pay], B = f.rfx == RatioFx::Fixed ? P : std::exp(log_exponent(w, r.base, i));
        const double rho = mkt_.corr.rho(mkt_.scalars[r.x].name, mkt_.scalars[r.y].name);
        double base = g.dB * B, spot = 0.0;
        auto dc = [&](std::size_t node, double e) { dlnS(r.x, node, e), dlnS(r.y, node, -e); };
        std::size_t j = 0;
        for (; j < n && r.fix[j].day <= now; ++j) {
            const auto& q = r.fix[j];
            const double e = g.dR * ratio_past(w, r, v, j);
            if (e == 0.0) continue;
            dc(q.a, (1.0 - q.u) * e);
            if (q.a == q.b) continue;
            dc(q.b, q.u * e);
            if (!vega) continue;
            const std::size_t a = seg_at_[r.x * N + q.a], b = seg_at_[r.y * N + q.a];
            const double sx = step_sigma(r.x, q.a), sy = step_sigma(r.y, q.a), k = e * bridge_time(q);
            dvol(r.x, a, k * (sx - rho * sy)), dvol(r.y, b, k * (sy - rho * sx));
        }
        double gl = 0.0, gr = 0.0;
        for (; j < n; ++j) {
            const auto& q = r.fix[j];
            const auto& s = r.spans[q.span];
            const int day0 = std::max(now, nodes_[s.left]);
            const double e = g.dp[j] * g.p[j], y = double(q.day - day0) / (nodes_[s.right] - day0);
            gl += (1.0 - y) * e, gr += y * e;
            if (vega && g.dvc[j] != 0.0) dcov(0, j, r.vs * g.dvc[j]);
            if (vega && g.dh[j] != 0.0) dcov(1, j, r.vs * g.dh[j]);
            if (vega && (g.dvc[j] != 0.0 || g.dh[j] != 0.0))
                joint_pieces(mkt_, r.x, r.y, now, q.day, [&](std::size_t a, std::size_t b, double tau) {
                    const double sx = sg_[sig_begin_[r.x] + a], sy = sg_[sig_begin_[r.y] + b];
                    dvol(r.x, a, r.vs * tau * (g.dvc[j] * 2.0 * (sx - rho * sy) + g.dh[j] * rho * sy));
                    dvol(r.y, b, r.vs * tau * (g.dvc[j] * 2.0 * (sy - rho * sx) + g.dh[j] * (rho * sx - 2.0 * sy)));
                });
            if (j + 1 < n && r.fix[j + 1].span == q.span) continue;
            dlog(s.r_log, gr);
            if (s.left > i) dlog(s.l_log, gl);
            else spot += gl, base += gl;
            gl = gr = 0.0;
        }
        if (vega && g.dvx != 0.0) dcov(2, 0, r.vs * g.dvx);
        if (vega && g.dvx != 0.0)
            joint_pieces(mkt_, r.x, r.y, now, r.fix.back().day, [&](std::size_t, std::size_t b, double tau) { dvol(r.y, b, r.vs * g.dvx * 2.0 * sg_[sig_begin_[r.y] + b] * tau); });
        if (spot != 0.0) dc(i, spot);
        if (f.rfx == RatioFx::Fixed) dlnP(f.s_pay, base);
        else dlog(r.base, base);
        if (g.dP != 0.0) dlnP(f.s_pay, g.dP * P);
    }

    // Forward do mês `s` da média, visto do nó i: ln F(dia) = lnL + slope * (dia - day0)
    template <class T>
    struct SpanLine {
        T lnL, slope;
        int day0;
    };
    template <class T>
    SpanLine<T> span_line(const Work<T>& w, const Flow& f, const typename AsianFlow::Span& s, std::size_t i, const T& lnS) const {
        auto ln_forward = [&](std::uint32_t node, std::uint32_t dom, std::uint32_t fgn) -> T {
            if (!f.fx) return lnS + f.mu * (node_time(node) - node_time(i));
            return lnS + aad::log(w.df[fgn]) - aad::log(w.df[dom]);
        };
        const bool inside = s.left <= i;
        SpanLine<T> o{inside ? lnS : ln_forward(s.left, s.l_dom, s.l_for), T(0.0), inside ? nodes_[i] : nodes_[s.left]};
        o.slope = (ln_forward(s.right, s.r_dom, s.r_for) - o.lnL) / double(nodes_[s.right] - o.day0);
        return o;
    }
    double growth_at(const AsianFlow& a, std::size_t x, int now, int day) const {
        if (flat_price_vol(x)) return a.growth[static_cast<std::size_t>(day - now)];
        const double g0 = a.growth[static_cast<std::size_t>(now)];
        return (a.growth[static_cast<std::size_t>(day)] - g0) / (1.0 + g0);
    }
    double rate_growth(const Flow& f, std::size_t i, std::size_t j, std::size_t ch, double g) const {  // soma os juros a e^{var} - 1
        if (f.cov == kNone) return g;
        const RateCov& q = covs_[f.cov];
        const std::size_t at = q.at(ch, i, j);
        return (1.0 + g) * (f.vs == 1.0 ? q.boost[at] : std::exp(f.vs * q.var[at])) - 1.0;
    }
    // Derivadas de um fluxo Daily: no que já fixou (dD), em ln de cada fixing futuro (eu, ev) e nas tabelas de DailyVar
    struct DailyGrad {
        double dD = 0.0;
        std::vector<double> eu, ev, du, dv, duv;
    };
    template <class T>
    T daily_past(const Work<T>& w, std::uint32_t x, const AsianFlow::Fix& q, const T& bridge) const {
        const T* S = &w.S[x * nodes_.size()];
        if (q.a == q.b) return S[q.a] * q.w;
        return aad::exp(aad::log(S[q.a]) * (1.0 - q.u) + aad::log(S[q.b]) * q.u + bridge * 0.5) * q.w;
    }
    // max( +-(D + sum p - sum r), 0 ), com p_j e r_j lognormais. O D já fixado vai para o lado em que é positivo:
    //   A = sum p + max(D, 0),  B = sum r + max(-D, 0),  var( ln A/B ) pelos segundos momentos exatos
    template <class T>
    T daily_value(Work<T>& w, const Flow& f, std::size_t i, const DailyVar<T>& v, DailyGrad* g = nullptr) const {
        const DailyFlow& d = dailies_[f.ratio];
        const std::size_t n = d.u.fix.size(), N = nodes_.size();
        const int now = nodes_[i];
        const T& P = w.df[f.s_pay];
        if (g) g->dD = 0.0, g->eu.assign(n, 0.0), g->ev = g->eu, g->du = g->eu, g->dv = g->eu, g->duv = g->eu;
        T D(d.known * f.known);
        std::size_t j0 = 0;
        for (; j0 < n && d.u.fix[j0].day <= now; ++j0) D += daily_past(w, d.x, d.u.fix[j0], v.bu[j0]) - daily_past(w, d.y, d.v.fix[j0], v.bv[j0]);
        w.avg.resize(2 * n);
        T *p = w.avg.data(), *r = p + n;
        T A(0.0), B(0.0);
        const T lnC = aad::log(w.S[d.x * N + i]), lnX = aad::log(w.S[d.y * N + i]);
        SpanLine<T> lu{}, lv{};
        for (std::size_t j = j0; j < n; ++j) {
            const auto &a = d.u.fix[j], &b = d.v.fix[j];
            if (j == j0 || a.span != d.u.fix[j - 1].span) lu = span_line(w, f, d.u.spans[a.span], i, lnC), lv = span_line(w, f, d.v.spans[b.span], i, lnX);
            p[j] = aad::exp(lu.lnL + lu.slope * double(a.day - lu.day0)) * a.w, r[j] = aad::exp(lv.lnL + lv.slope * double(b.day - lv.day0)) * b.w;
            if (f.lag != kNone) p[j] *= lag_factor(w, f.lag, i, j);
            if (f.lag_y != kNone) r[j] *= lag_factor(w, f.lag_y, i, j);
            A += p[j], B += r[j];
        }
        auto intrinsic = [&]() -> T {
            const T pay = (D + A - B) * f.w;
            if (g && value_of(pay) > 0.0) {
                g->dD = value_of(P) * f.a * f.w;
                for (std::size_t j = j0; j < n; ++j) g->eu[j] = g->dD * value_of(p[j]), g->ev[j] = -g->dD * value_of(r[j]);
            }
            return P * aad::positive_part(pay) * f.a;
        };
        if (j0 == n) return intrinsic();
        const T *gu = &v.gu[i * n], *gv = &v.gv[i * n], *guv = &v.guv[i * n];
        T Qu(0.0), Qv(0.0), Q(0.0), tp(0.0), tr(0.0);
        for (std::size_t j = n; j-- > j0;) {
            Qu += p[j] * (p[j] + 2.0 * tp) * gu[j], Qv += r[j] * (r[j] + 2.0 * tr) * gv[j];
            Q += (p[j] * (r[j] + tr) + r[j] * tp) * guv[j];
            tp += p[j], tr += r[j];
        }
        const bool up = value_of(D) > 0.0;
        const T a = up ? T(A + D) : A, b = up ? B : T(B - D);
        const T ku = Qu / (a * a), kv = Qv / (b * b), k = Q / (a * b);
        const T var = aad::log(T(1.0 + ku)) + aad::log(T(1.0 + kv)) - 2.0 * aad::log(T(1.0 + k));
        if (value_of(var) <= kNoVar * value_of(gu[n - 1])) return intrinsic();
        const T sd = aad::sqrt(var), d1 = aad::log(T(a / b)) / sd + 0.5 * sd;
        const T N1 = aad::normal_cdf(T(d1 * f.w)), N2 = aad::normal_cdf(T((d1 - sd) * f.w));
        if (g) {
            const double c = value_of(P) * f.a, a0 = value_of(a), b0 = value_of(b), z = value_of(d1);
            const double dvar = c * a0 * std::exp(-0.5 * z * z) * 0.3989422804014327 / (2.0 * value_of(sd));
            const double hu = dvar / (1.0 + value_of(ku)), hv = dvar / (1.0 + value_of(kv)), h = -2.0 * dvar / (1.0 + value_of(k));
            const double dA = c * f.w * value_of(N1) - (2.0 * hu * value_of(ku) + h * value_of(k)) / a0;
            const double dB = -c * f.w * value_of(N2) - (2.0 * hv * value_of(kv) + h * value_of(k)) / b0;
            const double qu = hu / (a0 * a0), qv = hv / (b0 * b0), q = h / (a0 * b0);  // dV / dQ
            g->dD = up ? dA : -dB;
            double tailp = value_of(tp), tailr = value_of(tr), pu = 0.0, ruv = 0.0, puv = 0.0, rv = 0.0;
            for (std::size_t j = j0; j < n; ++j) {
                const double pj = value_of(p[j]), rj = value_of(r[j]), u = value_of(gu[j]), x = value_of(gv[j]), y = value_of(guv[j]);
                g->eu[j] = pj * (dA + 2.0 * qu * (pu + u * tailp) + q * (ruv + y * tailr));
                g->ev[j] = rj * (dB + 2.0 * qv * (rv + x * tailr) + q * (puv + y * tailp));
                tailp -= pj, tailr -= rj;
                g->du[j] = qu * pj * (pj + 2.0 * tailp), g->dv[j] = qv * rj * (rj + 2.0 * tailr), g->duv[j] = q * (pj * (rj + tailr) + rj * tailp);
                pu += u * pj, rv += x * rj, puv += y * pj, ruv += y * rj;
            }
        }
        return P * (a * N1 - b * N2) * (f.a * f.w);
    }
    // Reverso: dlnP, dlnS e dvol(ativo, faixa, valor)
    template <class DlnP, class DlnS, class Dvol, class Dcov, class Dlag>
    void scatter_daily(Work<double>& w, const Flow& f, std::size_t i, bool vega, DlnP&& dlnP, DlnS&& dlnS, Dvol&& dvol, Dcov&& dcov, Dlag&& dlag) const {
        const DailyFlow& d = dailies_[f.ratio];
        const DailyVar<double>& v = daily_var_[f.ratio];
        thread_local DailyGrad g;
        const double V = daily_value(w, f, i, v, &g);
        if (g.dD == 0.0 && V == 0.0) return;
        dlnP(f.s_pay, V);
        const std::size_t n = d.u.fix.size(), N = nodes_.size();
        const int now = nodes_[i];
        std::size_t j0 = 0;
        auto to_past = [&](std::uint32_t x, const AsianFlow::Fix& q, double e) {
            dlnS(x, q.a, (1.0 - q.u) * e);
            if (q.a == q.b) return;
            dlnS(x, q.b, q.u * e);
            if (vega) dvol(x, seg_at_[x * N + q.a], e * q.var * step_sigma(x, q.a));
        };
        for (; j0 < n && d.u.fix[j0].day <= now; ++j0) {
            to_past(d.x, d.u.fix[j0], g.dD * daily_past(w, d.x, d.u.fix[j0], v.bu[j0]));
            to_past(d.y, d.v.fix[j0], -g.dD * daily_past(w, d.y, d.v.fix[j0], v.bv[j0]));
        }
        auto to_future = [&](std::uint32_t x, const AsianFlow& a, const std::vector<double>& e) {
            double gl = 0.0, gr = 0.0, all = 0.0;
            for (std::size_t j = j0; j < n; ++j) {
                const auto& q = a.fix[j];
                const auto& s = a.spans[q.span];
                const int day0 = std::max(now, nodes_[s.left]);
                const double y = double(q.day - day0) / (nodes_[s.right] - day0);
                gl += (1.0 - y) * e[j], gr += y * e[j], all += e[j];
                if (j + 1 < n && a.fix[j + 1].span == q.span) continue;
                if (s.left > i) dlnP(s.l_for, gl), dlnP(s.l_dom, -gl);
                dlnP(s.r_for, gr), dlnP(s.r_dom, -gr);
                gl = gr = 0.0;
            }
            if (all != 0.0) dlnS(x, i, all);
        };
        to_future(d.x, d.u, g.eu), to_future(d.y, d.v, g.ev);
        if (!vega) return;
        for (std::size_t j = j0; j < n; ++j) dlag(f.lag, j, -g.eu[j]), dlag(f.lag_y, j, -g.ev[j]);
        const double rho = mkt_.corr.rho(mkt_.scalars[d.x].name, mkt_.scalars[d.y].name);
        for (std::size_t j = j0; j < n; ++j) {
            const double du = g.du[j] * (1.0 + v.gu[i * n + j]), dv = g.dv[j] * (1.0 + v.gv[i * n + j]), dc = g.duv[j] * (1.0 + v.guv[i * n + j]);
            if (du == 0.0 && dv == 0.0 && dc == 0.0) continue;
            dcov(0, j, d.vs * du), dcov(1, j, d.vs * dv), dcov(2, j, d.vs * dc);
            joint_pieces(mkt_, d.x, d.y, now, d.u.fix[j].day, [&](std::size_t a, std::size_t b, double tau) {
                const double sx = sg_[sig_begin_[d.x] + a], sy = sg_[sig_begin_[d.y] + b];
                dvol(d.x, a, d.vs * tau * (2.0 * du * sx + dc * rho * sy)), dvol(d.y, b, d.vs * tau * (2.0 * dv * sy + dc * rho * sx));
            });
        }
    }
    static constexpr double kNoVar = 1e-10;  // S(t_fix) e a média são a mesma coisa: sem opcionalidade
    // Valor da média ou da opção sobre ela em t_i. `var(d0, d1)`: variância entre dois dias, em double ou na fita com vega
    template <class T, class Var>
    T asian_value(Work<T>& w, const Flow& f, std::size_t i, Var&& var_of, const std::vector<std::decay_t<decltype(std::declval<Var>()(0, 1))>>* rates) const {
        using V = decltype(var_of(0, 1));
        const AsianFlow& a = asians_[f.asian];
        const T* S = &w.S[f.x * nodes_.size()];
        const T& P = w.df[f.s_pay];
        const int now = nodes_[i];
        T R(a.known * f.known);
        std::size_t j0 = 0;
        auto past = [&](const typename AsianFlow::Fix& q) -> T {
            if (q.a == q.b) return S[q.a] * q.w;
            const V bridge = [&]() -> V {  // o passado do caminho: a vol que o simulou
                if constexpr (std::is_same_v<V, double>) return variance(f.x, nodes_[q.a], nodes_[q.b]);
                else return var_of(nodes_[q.a], nodes_[q.b]);
            }();
            return aad::exp(aad::log(S[q.a]) * (1.0 - q.u) + aad::log(S[q.b]) * q.u + bridge * (0.5 * q.u * (1.0 - q.u))) * q.w;
        };
        for (; j0 < a.fix.size() && a.fix[j0].day <= now; ++j0) R += past(a.fix[j0]);
        const std::size_t n = a.fix.size();
        if (a.floating && a.last.day <= now) return P * aad::positive_part(T((past(a.last) - R) * f.w)) * f.a;
        if (!a.floating && j0 == n) return f.option ? T(P * aad::positive_part(T((R - f.strike) * f.w)) * f.a) : T(P * R * f.a);
        const T lnS = aad::log(S[i]);
        w.avg.resize(n);
        T M(0.0);
        SpanLine<T> line{};
        for (std::size_t j = j0; j < n; ++j) {
            const auto& q = a.fix[j];
            if (j == j0 || q.span != a.fix[j - 1].span) line = span_line(w, f, a.spans[q.span], i, lnS);
            w.avg[j] = aad::exp(line.lnL + line.slope * double(q.day - line.day0)) * q.w;
            if (f.lag != kNone) w.avg[j] *= lag_factor(w, f.lag, i, j);
            M += w.avg[j];
        }
        if (!f.option) return P * (R + M) * f.a;
        auto growth = [&](std::size_t j, std::size_t ch) {  // e^{variância até o fixing j} - 1. Canal 1: covariância com o câmbio do strike
            const int day = a.fix[j].day;
            if constexpr (std::is_same_v<V, double>) return rate_growth(f, i, j, ch, growth_at(a, f.x, now, day));
            else return T(aad::exp((rates ? V(var_of(now, day) + (*rates)[covs_[f.cov].at(ch, i, j)]) : var_of(now, day)) * f.vs) - 1.0);
        };
        T Q(0.0), tail(0.0), C(0.0);  // Var(média que falta) = sum_jk p_j p_k (e^{sigma^2 min(t_j,t_k)} - 1)
        if (f.option)
            for (std::size_t j = n; j-- > j0;) {
                Q += w.avg[j] * (w.avg[j] + 2.0 * tail) * growth(j, 0);
                if (a.floating) C += w.avg[j] * growth(j, 1);  // Cov(S, média) / F
                tail += w.avg[j];
            }
        if (a.floating) {
            line = span_line(w, f, a.spans[a.last.span], i, lnS);
            T F = aad::exp(line.lnL + line.slope * double(a.last.day - line.day0));
            if (f.lag != kNone) F *= lag_factor(w, f.lag, i, n);
            const T B = R + M;
            const T var(rates ? V(var_of(now, a.last.day) + (*rates)[covs_[f.cov].at(2, i, 0)]) : var_of(now, a.last.day));
            const T v2 = var + aad::log(T(1.0 + Q / (B * B))) - 2.0 * aad::log(T(1.0 + C / B));
            if (value_of(v2) <= kNoVar * value_of(var)) return P * aad::positive_part(T((F - B) * f.w)) * f.a;
            const T sd = aad::sqrt(v2), d1 = aad::log(T(F / B)) / sd + 0.5 * sd;
            return P * (F * aad::normal_cdf(T(d1 * f.w)) - B * aad::normal_cdf(T((d1 - sd) * f.w))) * (f.a * f.w);
        }
        const T K = f.strike - R;
        if (value_of(K) <= 0.0) return f.w > 0.0 ? T(P * (M - K) * f.a) : T(0.0);  // o que fixou já passou do strike
        const T sd = aad::sqrt(T(aad::log(T(1.0 + Q / (M * M)))));
        const T d1 = aad::log(T(M / K)) / sd + 0.5 * sd;
        return P * (M * aad::normal_cdf(T(d1 * f.w)) - K * aad::normal_cdf(T((d1 - sd) * f.w))) * (f.a * f.w);
    }

    // ln R esperado em t_i (exato: ver GenericFloatLeg)
    template <class T>
    T log_growth(const Work<T>& w, std::uint32_t j, std::size_t i) const {
        const FloatFlow& f = floats_[j];
        if (f.fix != kNone && i > f.fix) return w.lnR[j];
        T g = -aad::log(w.df[f.s_end]);
        if (i < f.start) return g + aad::log(w.df[f.s_start]);
        if (f.fix == kNone) g += w.lnBp[f.proj * nodes_.size() + i] - w.lnBp[f.proj * nodes_.size() + f.start];
        return g;
    }

    // E[ max( +-(R - strike), 0 ) ] visto do nó i, por unidade de N
    template <class T>
    T caplet_value(const Work<T>& w, const FloatFlow& f, std::uint32_t j, std::size_t i) const {
        const T F = aad::exp(log_growth(w, j, i));
        const Caplet& q = caplets_[f.opt];
        if (!(q.var[i] > kKnownRate)) return aad::positive_part(T((F - f.strike) * f.w));
        auto black = [&](const auto& sd) {
            const T d1 = aad::log(F / f.strike) / sd + 0.5 * sd;
            return aad::positive_part(T((F * aad::normal_cdf(T(d1 * f.w)) - f.strike * aad::normal_cdf(T((d1 - sd) * f.w))) * f.w));  // o arredondamento, muito fora do dinheiro, pode dar -1e-323
        };
        if constexpr (std::is_same_v<T, aad::Number>)
            if (w.tv) return black(T(aad::sqrt(w.tv->rate[f.opt][i])));
        return black(std::sqrt(q.var[i]));
    }

    template <class T>
    T price(Work<T>& w, std::size_t k, std::size_t i) const {
        const TradeC& t = trades_[k];
        T v(0.0);
        std::uint32_t& q = w.first[k];
        while (q < t.f1 && flows_[q].pay <= i) ++q;
        for (std::uint32_t j = q; j < t.f1; ++j) {
            Flow shifted;
            const Flow& f = at_node(flows_[j], i, shifted);
            const T& P = w.df[f.s_pay];
            if (f.kind == FlowKind::Fixed) {
                v += P * f.a;
            } else if (f.kind == FlowKind::Credit || f.kind == FlowKind::Cash) {
                T c(f.a);
                if (f.x != kNone) c = c * w.S[f.x * nodes_.size() + i];
                if (f.kind == FlowKind::Credit) c = c * P;
                if (i < f.fix) c = c * w.df[f.s_dom];
                v += c;
            } else if (f.kind == FlowKind::Log) {
                v += log_value(w, f, i);
            } else if (f.kind == FlowKind::Ratio) {
                if constexpr (std::is_same_v<T, double>) v += ratio_value(w, f, i, ratio_var_[f.ratio]);
                else v += ratio_value(w, f, i, w.tv ? w.tv->ratio[f.ratio] : ratio_const_[f.ratio]);
            } else if (f.kind == FlowKind::Daily) {
                if constexpr (std::is_same_v<T, double>) v += daily_value(w, f, i, daily_var_[f.ratio]);
                else v += daily_value(w, f, i, w.tv ? w.tv->daily[f.ratio] : daily_const_[f.ratio]);
            } else if (f.kind == FlowKind::Asian) {
                if constexpr (std::is_same_v<T, aad::Number>) {
                    if (w.tv) {
                        v += asian_value(w, f, i, [&](int a, int b) { return variance(w.tv->vol.sigma[f.x], f.x, a, b); }, f.cov == kNone ? nullptr : &w.tv->cov[f.cov]);
                        continue;
                    }
                }
                v += asian_value(w, f, i, [&](int a, int b) { return price_variance(f.x, a, b); }, f.cov == kNone ? nullptr : &covs_[f.cov].var);
            } else if (i >= f.fix) {  // já fixou, ainda não pagou
                const T& s = w.S[f.x * nodes_.size() + f.fix];
                if (f.look != kNone) {
                    v += P * lookback_known(w, f) * f.a;
                    continue;
                }
                if (f.bar != kNone) {
                    const T& alive = w.alive[f.bar * nodes_.size() + f.fix];
                    v += P * aad::positive_part(T((s - f.strike) * f.w)) * (barriers_[f.bar].in ? T(1.0 - alive) : alive) * f.a;
                    continue;
                }
                v += f.kind == FlowKind::Scalar ? P * s * f.a : P * aad::positive_part(T((s - f.strike) * f.w)) * f.a;
            } else if (f.kind == FlowKind::Scalar) {
                v += forward_of(w, f, i) * P * f.a;
            } else {
                const T F = forward_of(w, f, i);
                if (f.look != kNone) {
                    if constexpr (std::is_same_v<T, aad::Number>)
                        if (w.tv) {
                            v += lookback_value<T>(w, f, i, P, F, T((f.fwd != kNone ? w.tv->fwd[f.fwd][i] : variance(w.tv->vol.sigma[f.x], f.x, nodes_[i], nodes_[f.fix])) * f.vs), w.tv->vol.sigma[f.x][seg_at_[f.x * nodes_.size() + i]]);
                            continue;
                        }
                    v += lookback_value<T>(w, f, i, P, F, T((f.fwd != kNone ? forwards_[f.fwd].var[i] : price_variance(f.x, nodes_[i], nodes_[f.fix])) * f.vs), T(price_sigma(f.x, i)));
                    continue;
                }
                if (f.bar != kNone) {
                    if constexpr (std::is_same_v<T, aad::Number>)
                        if (w.tv) {
                            v += barrier_value<T>(w, f, i, P, F, T((f.fwd != kNone ? w.tv->fwd[f.fwd][i] : variance(w.tv->vol.sigma[f.x], f.x, nodes_[i], nodes_[f.fix])) * f.vs), w.tv->vol.sigma[f.x][seg_at_[f.x * nodes_.size() + i]], T(variance(w.tv->vol.sigma[f.x], f.x, nodes_[i], nodes_[f.fix]) * f.vs));
                            continue;
                        }
                    v += barrier_value<T>(w, f, i, P, F, T((f.fwd != kNone ? forwards_[f.fwd].var[i] : price_variance(f.x, nodes_[i], nodes_[f.fix])) * f.vs), T(price_sigma(f.x, i)), T(price_variance(f.x, nodes_[i], nodes_[f.fix]) * f.vs));
                    continue;
                }
                auto black = [&](const auto& sd) {
                    const T d1 = aad::log(F / f.strike) / sd + 0.5 * sd;
                    v += P * (F * aad::normal_cdf(T(d1 * f.w)) - f.strike * aad::normal_cdf(T((d1 - sd) * f.w))) * (f.a * f.w);
                };
                if constexpr (std::is_same_v<T, aad::Number>) {
                    if (w.tv) {
                        black(T(aad::sqrt((f.fwd != kNone ? w.tv->fwd[f.fwd][i] : variance(w.tv->vol.sigma[f.x], f.x, nodes_[i], nodes_[f.fix])) * f.vs)));
                        continue;
                    }
                }
                black(std::sqrt((f.fwd != kNone ? forwards_[f.fwd].var[i] : price_variance(f.x, nodes_[i], nodes_[f.fix])) * f.vs));
            }
        }
        for (std::uint32_t j = t.l0; j < t.l1; ++j) {
            const CdiLeg& l = legs_[j];
            if (i < l.begin || i >= l.end) continue;
            v += aad::exp(w.lnB[i] - w.lnB[l.reset[i]]) * l.n[i];
        }
        for (std::uint32_t j = t.r0; j < t.r1; ++j) {
            if (floats_[j].pay <= i) continue;
            FloatFlow shifted;
            const FloatFlow& f = at_node(floats_[j], i, shifted);
            T c(f.b);
            if (f.a != 0.0 && f.opt != kNone) c += caplet_value(w, f, j, i) * f.a;
            else if (f.a != 0.0) c += aad::exp(log_growth(w, j, i)) * f.a;
            c = c * w.df[f.s_pay];
            v += f.x == kNone ? c : T(c * w.S[f.x * nodes_.size() + i]);
        }
        return v;
    }

    // Reverso de asian_value: derivadas em ln P, ln S de cada nó e vol do ativo por faixa, dvol(faixa, valor)
    // dcov(canal, fixing, valor) e dlag(tabela, fixing, valor)
    template <class DlnP, class DlnS, class Dvol, class Dcov, class Dlag>
    void scatter_asian(Work<double>& w, const Flow& f, std::size_t i, DlnP&& dlnP, DlnS&& dlnS, Dvol&& dvol, Dcov&& dcov, Dlag&& dlag) const {
        const AsianFlow& a = asians_[f.asian];
        const double* S = &w.S[f.x * nodes_.size()];
        const double c = w.df[f.s_pay] * f.a;
        const int now = nodes_[i];
        const std::size_t n = a.fix.size();
        auto past = [&](const AsianFlow::Fix& q) {
            return q.w * (q.a == q.b ? S[q.a] : std::exp((1.0 - q.u) * std::log(S[q.a]) + q.u * std::log(S[q.b]) + 0.5 * step_sigma(f.x, q.a) * step_sigma(f.x, q.a) * q.var));
        };
        double R = a.known * f.known, M = 0.0;
        std::size_t j0 = 0;
        for (; j0 < n && a.fix[j0].day <= now; ++j0) R += past(a.fix[j0]);
        const double lnS = std::log(S[i]);
        w.avg.resize(n);
        SpanLine<double> line{};
        for (std::size_t j = j0; j < n; ++j) {
            const auto& q = a.fix[j];
            if (j == j0 || q.span != a.fix[j - 1].span) line = span_line(w, f, a.spans[q.span], i, lnS);
            M += w.avg[j] = q.w * std::exp(line.lnL + line.slope * (q.day - line.day0)) * (f.lag == kNone ? 1.0 : lag_factor(w, f.lag, i, j));
        }
        // V = c * g(R, p_j);  dR = dV/dR;  dM e dQ: por M e pela variância, com p_j na soma
        double V = c * (R + M), dR = c, dM = c, dQ = 0.0, dC = 0.0;
        double Q = 0.0, C = 0.0;
        const double* sg = &sg_[sig_begin_[f.x]];
        const std::size_t steps = mkt_.scalars[f.x].vol_steps();
        w.dvar.assign(2 * steps, 0.0);  // [faixa]: derivadas de Q e, depois, de C na vol da faixa
        double *Qs = w.dvar.data(), *Cs = Qs + steps;
        if (f.option) {
            double sum = 0.0;
            for (std::size_t j = n; j-- > j0;) {
                const double g0 = growth_at(a, f.x, now, a.fix[j].day), g = rate_growth(f, i, j, 0, g0), pp = w.avg[j] * (w.avg[j] + 2.0 * sum);
                const double gl = a.floating ? rate_growth(f, i, j, 1, g0) : 0.0;
                Q += pp * g;
                if (a.floating) C += w.avg[j] * gl;
                vol_pieces(f.x, now, a.fix[j].day, [&](std::size_t b, double tau) {
                    const double dv = 2.0 * sg[b] * tau * f.vs;
                    Qs[b] += pp * (g + 1.0) * dv;
                    if (a.floating) Cs[b] += w.avg[j] * (gl + 1.0) * dv;
                });
                sum += w.avg[j];
            }
        }
        auto to_past = [&](const AsianFlow::Fix& q, double e) {  // e = dV/d ln(fixing)
            dlnS(f.x, q.a, (1.0 - q.u) * e);
            if (q.a == q.b) return;
            dlnS(f.x, q.b, q.u * e);
            dvol(seg_at_[f.x * nodes_.size() + q.a], e * q.var * step_sigma(f.x, q.a));
        };
        auto weight = [&](const AsianFlow::Fix& q) {  // peso do fim do mês no ln do forward
            const int day0 = std::max(now, nodes_[a.spans[q.span].left]);
            return double(q.day - day0) / (nodes_[a.spans[q.span].right] - day0);
        };
        auto to_span = [&](const AsianFlow::Span& s, double gl, double gr) {
            if (!f.fx) return;
            if (s.left > i) dlnP(s.l_for, gl), dlnP(s.l_dom, -gl);
            dlnP(s.r_for, gr), dlnP(s.r_dom, -gr);
        };
        double all = 0.0;  // peso total em ln S(t_i)
        if (a.floating) {
            const auto& q = a.last;
            const bool known = q.day <= now;
            double F, B = R + M, dF;
            if (known) {
                F = past(q);
            } else {
                line = span_line(w, f, a.spans[q.span], i, lnS);
                F = std::exp(line.lnL + line.slope * (q.day - line.day0)) * (f.lag == kNone ? 1.0 : lag_factor(w, f.lag, i, n));
            }
            const double var = known ? 0.0 : variance(f.x, now, q.day) + (f.cov == kNone ? 0.0 : covs_[f.cov].var[covs_[f.cov].at(2, i, 0)]), k = Q / (B * B), h = C / B;
            const double v2 = known ? 0.0 : var + std::log1p(k) - 2.0 * std::log1p(h);
            if (known || v2 <= kNoVar * var) {
                V = c * f.w * (F - B);
                if (V * c <= 0.0) return;
                dF = c * f.w * F, dR = dM = -c * f.w;
            } else {
                const double sd = std::sqrt(v2), d1 = std::log(F / B) / sd + 0.5 * sd;
                const double N1 = aad::normal_cdf(d1 * f.w), N2 = aad::normal_cdf((d1 - sd) * f.w);
                const double D = c * F * std::exp(-0.5 * d1 * d1) * 0.3989422804014327 / (2.0 * sd);  // dV / d v2
                V = c * f.w * (F * N1 - B * N2), dF = c * f.w * F * N1;
                dQ = D / (B * B * (1.0 + k)), dC = -2.0 * D / (B * (1.0 + h));
                dR = dM = -c * f.w * N2 - 2.0 * dQ * k * B - dC * h;
                for (std::size_t b = 0; b < steps; ++b) dvol(b, dQ * Qs[b] + dC * Cs[b]);
                vol_pieces(f.x, now, q.day, [&](std::size_t b, double tau) { dvol(b, D * 2.0 * sg[b] * tau); });
                dcov(2, 0, D);
            }
            if (known) {
                to_past(q, dF);
            } else {
                const double y = weight(q);
                to_span(a.spans[q.span], (1.0 - y) * dF, y * dF);
                dlag(f.lag, n, -dF);
                all += dF;
            }
        } else if (f.option) {
            const double K = f.strike - R;
            if (j0 == n || K <= 0.0) {
                const double pay = f.w * (R + M - f.strike);
                if (pay <= 0.0 || (j0 < n && f.w < 0.0)) return;
                V = c * pay, dR = dM = c * f.w;
            } else {
                const double q = Q / (M * M), sd = std::sqrt(std::log1p(q)), d1 = std::log(M / K) / sd + 0.5 * sd;
                const double N1 = aad::normal_cdf(d1 * f.w), N2 = aad::normal_cdf((d1 - sd) * f.w);
                const double dsd = c * M * std::exp(-0.5 * d1 * d1) * 0.3989422804014327;  // igual para call e put
                V = c * f.w * (M * N1 - K * N2), dR = c * f.w * N2;
                dQ = dsd / (2.0 * sd * (1.0 + q) * M * M);  // d sd / d Q
                dM = c * f.w * N1 - 2.0 * dQ * q * M;
                for (std::size_t b = 0; b < steps; ++b) dvol(b, dQ * Qs[b]);
            }
        }
        dlnP(f.s_pay, V);
        for (std::size_t j = 0; j < j0; ++j) to_past(a.fix[j], dR * past(a.fix[j]));
        double tail = M, head = 0.0, gl = 0.0, gr = 0.0;
        for (std::size_t j = j0; j < n; ++j) {
            const auto& q = a.fix[j];
            const double p = w.avg[j], g0 = dQ != 0.0 ? growth_at(a, f.x, now, q.day) : 0.0, g = dQ != 0.0 ? rate_growth(f, i, j, 0, g0) : 0.0;
            const double gc = dC != 0.0 ? rate_growth(f, i, j, 1, g0) : 0.0;
            const double e = p * (dM + 2.0 * dQ * (g * tail + head) + dC * gc);  // tail: p_j e os seguintes; head: sum g_k p_k antes
            tail -= p, head += g * p, all += e;
            dlag(f.lag, j, -e);
            if (dQ != 0.0) dcov(0, j, dQ * p * (p + 2.0 * tail) * (g + 1.0) * f.vs);
            if (dC != 0.0) dcov(1, j, dC * p * (gc + 1.0) * f.vs);
            const double y = weight(q);
            gl += (1.0 - y) * e, gr += y * e;
            if (j + 1 < n && a.fix[j + 1].span == q.span) continue;
            to_span(a.spans[q.span], gl, gr);
            gl = gr = 0.0;
        }
        if (all != 0.0) dlnS(f.x, i, all);
    }

    // Reverso da lookback. O extremo depende só das duas pontas do passo em que ele aconteceu
    template <class DlnP, class DlnS, class Dlag, class Dsig, class Dvar>
    void scatter_lookback(Work<double>& w, const Flow& f, std::size_t i, DlnP&& dlnP, DlnS&& dlnS, Dlag&& dlag, Dsig&& dsig, Dvar&& dvar) const {
        const LookbackState& q = lookbacks_[f.look];
        const std::size_t N = nodes_.size(), at = std::min<std::size_t>(i, f.fix);
        const double s = q.side(), P = w.df[f.s_pay], S = w.S[f.x * N + at], lnM = peak_of(w, f, at);
        const int who = peak_wins(lnM, std::log(S), f, q);
        double dM = 0.0;  // em ln do extremo
        if (i >= f.fix) {
            dlnP(f.s_pay, P * lookback_known(w, f) * f.a);
            if (who == 2) return;
            dM = P * f.a * s * (who == 1 ? S : std::exp(lnM));
            if (q.floating) dlnS(f.x, f.fix, -P * f.a * s * S);
        } else {
            using barrier::Dual;
            const double F = forward_of(w, f, i), v = (f.fwd != kNone ? forwards_[f.fwd].var[i] : variance(f.x, nodes_[i], nodes_[f.fix])) * f.vs, k = P * f.a;
            const double lnL = who == 2 ? std::log(f.strike) : who == 1 ? std::log(S) : lnM, shift = q.daily ? s * barrier::kDailyShift * step_sigma(f.x, i) : 0.0, back = std::exp(-shift);
            const Dual o = lookback::beyond<Dual>(Dual::input(std::log(S), 0), Dual::input(std::log(F), 1), Dual::input(lnL + shift, 2), Dual::input(v, 3), s);
            const double known = who == 2 ? 0.0 : s * (std::exp(lnL) - (q.floating ? F : f.strike)), dF = k * (back * o.d[1] - (q.floating ? s * F : 0.0));
            dlnP(f.s_pay, k * (known + back * o.v)), dlnS(f.x, i, k * back * o.d[0] + dF), dvar(k * back * o.d[3]);
            if (q.daily) dsig(seg_at_[f.x * N + i], k * back * (o.d[2] - o.v) * s * barrier::kDailyShift);
            if (f.fx) dlnP(f.s_for, dF), dlnP(f.s_dom, -dF), dlag(f.lag, 0, -dF);
            if (who != 2) dM = k * (s * std::exp(lnL) + back * o.d[2]);
        }
        if (dM == 0.0) return;
        const std::uint32_t j = w.peak_at[f.look * N + at];
        if (who == 1) dlnS(f.x, at, dM);
        else if (j == 0) dlnS(f.x, 0, dM);
        else if (j != kNone) {
            double g[3];
            peak_step(w, q, j - 1, g);
            dlnS(f.x, j - 1, dM * g[0]), dlnS(f.x, j, dM * g[1]), dsig(seg_at_[f.x * N + j - 1], dM * g[2]);
        }
    }

    // Reverso da opção com barreira. A probabilidade de estar viva depende do câmbio em todos os nós até aqui
    template <class DlnP, class DlnS, class Dlag, class Dsig, class Dvar, class Dedge>
    void scatter_barrier(Work<double>& w, const Flow& f, std::size_t i, DlnP&& dlnP, DlnS&& dlnS, Dlag&& dlag, Dsig&& dsig, Dvar&& dvar, Dedge&& dedge) const {
        const BarrierState& q = barriers_[f.bar];
        const std::size_t N = nodes_.size(), at = std::min<std::size_t>(i, f.fix);
        const double alive = w.alive[f.bar * N + at], P = w.df[f.s_pay], sign = q.in ? -1.0 : 1.0;
        double dq = 0.0;  // dV / d alive
        if (i >= f.fix) {
            const double s = w.S[f.x * N + f.fix], pay = (s - f.strike) * f.w, live = q.in ? 1.0 - alive : alive;
            if (pay <= 0.0) return;
            dlnP(f.s_pay, P * pay * live * f.a), dlnS(f.x, f.fix, P * s * f.w * live * f.a);
            dq = sign * P * pay * f.a;
        } else {
            const double F = forward_of(w, f, i), v = (f.fwd != kNone ? forwards_[f.fwd].var[i] : variance(f.x, nodes_[i], nodes_[f.fix])) * f.vs;
            double V = 0.0, dF = 0.0, dS = 0.0, dv = 0.0;
            if (q.american) {
                if (alive <= 0.0) return;
                using D5 = barrier::DualN<5>;
                const double fix = w.df[f.s_dom];
                const D5 o = american::value<D5>(D5::input(std::log(w.S[f.x * N + i]), 0), D5::input(std::log(F), 1), D5::input(std::log(fix), 2), D5::input(variance(f.x, nodes_[i], nodes_[f.fix]) * f.vs, 3), D5::input(v, 4), f.strike, f.w);
                dq = P / fix * f.a * o.v, V = dq * alive;
                const double k = P / fix * f.a * alive;
                dS = k * o.d[0], dF = k * o.d[1], dv = k * o.d[4];
                vol_pieces(f.x, nodes_[i], nodes_[f.fix], [&](std::size_t b, double tau) { dsig(b, k * o.d[3] * f.vs * 2.0 * sg_[sig_begin_[f.x] + b] * tau); });
                dlnP(f.s_dom, k * o.d[2] - V);
            } else if (alive > 0.0) {
                using barrier::Dual;
                const double lnH = std::log(f.level) + (q.daily ? q.side() * barrier::kDailyShift * step_sigma(f.x, i) : 0.0);
                const Dual o = barrier::alive_payoff<Dual>(Dual::input(std::log(w.S[f.x * N + i]), 0), Dual::input(std::log(F), 1), Dual::input(lnH, 2), Dual::input(v, 3), f.strike, f.w, q.up);
                const double k = sign * P * f.a;
                dq = k * o.v, V = dq * alive;
                dS = k * alive * o.d[0], dF = k * alive * o.d[1], dv = k * alive * o.d[3];
                if (q.daily) dsig(seg_at_[f.x * N + i], k * alive * o.d[2] * q.side() * barrier::kDailyShift);
            }
            if (q.in) {
                const double sd = std::sqrt(v), d1 = std::log(F / f.strike) / sd + 0.5 * sd, g = P * F * aad::normal_cdf(d1 * f.w) * f.a * f.w;
                V += g - P * f.strike * aad::normal_cdf((d1 - sd) * f.w) * f.a * f.w, dF += g;
                dv += P * F * std::exp(-0.5 * d1 * d1) * 0.3989422804014327 / (2.0 * sd) * f.a;
            }
            dlnP(f.s_pay, V), dlnS(f.x, i, dS + dF), dvar(dv);
            if (f.fx) dlnP(f.s_for, dF), dlnP(f.s_dom, -dF), dlag(f.lag, 0, -dF);
        }
        if (dq == 0.0 || alive <= 0.0) return;
        for (std::size_t m = 0; m < at; ++m) {
            double g[3];
            const double e = dq * alive / no_touch_step(w, q, m, g);
            if (g[0] == 0.0 && g[1] == 0.0) continue;  // longe da barreira
            dlnS(f.x, m, e * g[0]), dlnS(f.x, m + 1, e * g[1]);
            if (q.american) dedge(m, -e * g[0]), dedge(m + 1, -e * g[1]);
            dsig(seg_at_[f.x * N + m], e * g[2]);
        }
    }

    // Adjunto escrito à mão do kernel: soma wt[medida] dV nos vetores G (por curva e nó) e ln S0
    void scatter(Work<double>& w, std::size_t k, std::size_t i, const Vec& wt, Acc& A, VegaPath* vp = nullptr) const {
        const std::size_t N = nodes_.size();
        auto dG = [&](std::size_t c, std::size_t n, double v) {
            Vec& a = A.G[c * N + n];
            for (std::size_t m = 0; m < kMeasures; ++m) a[m] += wt[m] * v;
        };
        auto dlnP = [&](std::uint32_t s, double v) {  // d ln P(t_i,T) = dG(i) - dG(T)
            dG(slots_[s].curve, i, v);
            dG(slots_[s].curve, slots_[s].node, -v);
            if (vp) axpy4(vp->lnP[s], wt, v);
        };
        auto dlnB = [&](std::size_t n, double v) {
            dG(num_, n, v);
            if (vp) axpy4(vp->lnB[n], wt, v);
        };
        auto dlnS = [&](std::uint32_t x, std::size_t n, double v) {
            for (std::size_t m = 0; m < kMeasures; ++m) A.X[x][m] += wt[m] * v;
            if (vp) axpy4(vp->lnS[x * N + n], wt, v);
            if (mkt_.scalars[x].drift.rate_differential) {
                dG(dom_[x], n, v);
                dG(for_[x], n, -v);
            }
        };
        auto dlog = [&](std::uint32_t at, double v) {  // v: derivada em ln do valor de logs_[at]
            if (v == 0.0) return;
            if (vp) axpy4(A.conv[logs_[at].begin + i], wt, v);
            for (const auto& l : logs_[at].terms) {
                if (l.index) dlnS(l.x, std::min<std::size_t>(i, l.node), l.c * v);
                if (i < l.node) {
                    dlnP(l.slot, l.c * v);
                } else {
                    dlnB(i, l.c * v);
                    dlnB(l.node, -l.c * v);
                }
            }
        };
        const TradeC& t = trades_[k];
        std::uint32_t& q = w.first[k];
        while (q < t.f1 && flows_[q].pay <= i) ++q;
        for (std::uint32_t j = q; j < t.f1; ++j) {
            Flow shifted;
            const Flow& f = at_node(flows_[j], i, shifted);
            const double P = w.df[f.s_pay];
            if (f.kind == FlowKind::Fixed) {
                dlnP(f.s_pay, P * f.a);
                continue;
            }
            if (f.kind == FlowKind::Credit || f.kind == FlowKind::Cash) {
                const double v = f.a * (f.x != kNone ? w.S[f.x * N + i] : 1.0) * (f.kind == FlowKind::Credit ? P : 1.0) * (i < f.fix ? w.df[f.s_dom] : 1.0);
                if (f.x != kNone) dlnS(f.x, i, v);
                if (f.kind == FlowKind::Credit) dlnP(f.s_pay, v);
                if (i < f.fix) dlnP(f.s_dom, v);
                continue;
            }
            if (f.kind == FlowKind::Log) {
                dlog(f.log, log_value(w, f, i));
                continue;
            }
            auto dcov = [&](std::size_t ch, std::size_t j, double v) {
                if (vp && f.cov != kNone) axpy4(A.conv[covs_[f.cov].begin + covs_[f.cov].at(ch, i, j)], wt, v);
            };
            auto dlag = [&](std::uint32_t id, std::size_t j, double v) {
                if (vp && id != kNone) axpy4(A.conv[covs_[id].begin + covs_[id].at(0, i, j)], wt, v);
            };
            if (f.kind == FlowKind::Ratio) {
                scatter_ratio(w, f, i, vp != nullptr, dlog, dlnP, dlnS, [&](std::size_t x, std::size_t b, double v) { axpy4(A.sig[sig_begin_[x] + b], wt, v); }, dcov);
                continue;
            }
            if (f.kind == FlowKind::Daily) {
                scatter_daily(w, f, i, vp != nullptr, dlnP, dlnS, [&](std::size_t x, std::size_t b, double v) { axpy4(A.sig[sig_begin_[x] + b], wt, v); }, dcov, dlag);
                continue;
            }
            if (f.kind == FlowKind::Asian) {
                scatter_asian(w, f, i, dlnP, dlnS, [&](std::size_t b, double v) { if (vp) axpy4(A.sig[sig_begin_[f.x] + b], wt, v); }, dcov, dlag);
                continue;
            }
            if (f.bar != kNone || f.look != kNone) {
                auto dsig = [&](std::size_t b, double v) { if (vp) axpy4(A.sig[sig_begin_[f.x] + b], wt, v); };
                auto dvar = [&](double v) {  // na variância até o fixing, já com o smile
                                    if (!vp) return;
                                    if (f.fwd != kNone) { axpy4(A.conv[forwards_[f.fwd].begin + i], wt, v * f.vs); return; }
                                    vol_pieces(f.x, nodes_[i], nodes_[f.fix], [&](std::size_t b, double tau) { axpy4(A.sig[sig_begin_[f.x] + b], wt, v * f.vs * 2.0 * sg_[sig_begin_[f.x] + b] * tau); });
                };
                f.bar != kNone ? scatter_barrier(w, f, i, dlnP, dlnS, dlag, dsig, dvar, [&](std::size_t n, double v) { axpy4(A.edge[f.bar * N + n], wt, v); }) : scatter_lookback(w, f, i, dlnP, dlnS, dlag, dsig, dvar);
                continue;
            }
            if (i >= f.fix) {
                const double s = w.S[f.x * N + f.fix];
                if (f.kind == FlowKind::Option && (s - f.strike) * f.w <= 0.0) continue;
                const double wa = f.kind == FlowKind::Option ? f.a * f.w : f.a;
                dlnP(f.s_pay, P * (f.kind == FlowKind::Option ? s - f.strike : s) * wa);
                dlnS(f.x, f.fix, P * s * wa);
                continue;
            }
            const double F = forward_of(w, f, i);
            double v = F * P * f.a, dF = v;  // dF: derivada em ln F
            if (f.kind == FlowKind::Option) {
                const double sd = std::sqrt((f.fwd != kNone ? forwards_[f.fwd].var[i] : variance(f.x, nodes_[i], nodes_[f.fix])) * f.vs);
                const double d1 = std::log(F / f.strike) / sd + 0.5 * sd;
                dF = P * F * aad::normal_cdf(d1 * f.w) * f.a * f.w;
                v = dF - P * f.strike * aad::normal_cdf((d1 - sd) * f.w) * f.a * f.w;
                if (vp && f.fwd != kNone)
                    axpy4(A.conv[forwards_[f.fwd].begin + i], wt, P * F * std::exp(-0.5 * d1 * d1) * 0.3989422804014327 * f.vs / (2.0 * sd) * f.a);
                else if (vp)  // vega de Black: a mesma para call e put. d sd / d sigma_b = sigma_b tau_b / sd
                    vol_pieces(f.x, nodes_[i], nodes_[f.fix], [&](std::size_t b, double tau) {
                        axpy4(A.sig[sig_begin_[f.x] + b], wt, P * F * std::exp(-0.5 * d1 * d1) * 0.3989422804014327 * (sg_[sig_begin_[f.x] + b] * tau * f.vs / sd) * f.a);
                    });
            }
            dlnP(f.s_pay, v);
            dlnS(f.x, i, dF);
            if (f.fx) {
                dlnP(f.s_for, dF);
                dlnP(f.s_dom, -dF);
                dlag(f.lag, 0, -dF);
            }
        }
        for (std::uint32_t j = t.l0; j < t.l1; ++j) {
            const CdiLeg& l = legs_[j];
            if (i < l.begin || i >= l.end) continue;
            const std::uint32_t r = l.reset[i];
            const double v = std::exp(w.lnB[i] - w.lnB[r]) * l.n[i];
            dlnB(i, v);
            dlnB(r, -v);
        }
        for (std::uint32_t j = t.r0; j < t.r1; ++j) {
            if (floats_[j].pay <= i) continue;
            FloatFlow shifted;
            const FloatFlow& f = at_node(floats_[j], i, shifted);
            const double XP = w.df[f.s_pay] * (f.x == kNone ? 1.0 : w.S[f.x * N + i]);
            double A1 = f.a != 0.0 ? XP * f.a * std::exp(log_growth(w, j, i)) : 0.0, v = A1 + XP * f.b;  // A1: derivada em g
            if (f.a != 0.0 && f.opt != kNone) {
                const Caplet& c = caplets_[f.opt];
                const double F = A1 / (XP * f.a), var = c.var[i];
                if (var > kKnownRate) {
                    const double sd = std::sqrt(var), d1 = std::log(F / f.strike) / sd + 0.5 * sd;
                    const double n1 = f.w * aad::normal_cdf(d1 * f.w), c0 = F * n1 - f.w * f.strike * aad::normal_cdf((d1 - sd) * f.w);
                    if (c0 <= 0.0) continue;
                    if (vp) axpy4(A.conv[c.begin + i], wt, A1 * std::exp(-0.5 * d1 * d1) * 0.3989422804014327 / (2.0 * sd));
                    A1 *= n1, v = XP * f.a * c0;
                } else {
                    if ((F - f.strike) * f.w <= 0.0) continue;
                    v = (A1 - XP * f.a * f.strike) * f.w, A1 *= f.w;
                }
            }
            dlnP(f.s_pay, v);
            if (f.x != kNone) dlnS(f.x, i, v);
            if (f.a == 0.0) continue;
            if (f.fix != kNone && i > f.fix) {  // ln R = ln P(u,S) - ln P(u,E) = G(E) - G(S)
                dG(f.p, f.pay, A1);
                dG(f.p, f.start, -A1);
                if (vp) axpy4(vp->lnR[j], wt, A1);
                continue;
            }
            dlnP(f.s_end, -A1);
            if (i < f.start) {
                dlnP(f.s_start, A1);
            } else if (f.fix == kNone) {
                dG(f.p, i, A1);
                dG(f.p, f.start, -A1);
                if (vp) axpy4(vp->lnBp[f.proj * N + i], wt, A1), axpy4(vp->lnBp[f.proj * N + f.start], wt, -A1);
            }
        }
    }

    // O trade k precisa de preço no nó i?
    bool needed(std::size_t k, std::size_t i) const {
        const TradeC& t = trades_[k];
        if (t.maturity <= i) return false;
        if (expo_of_node_[i] != kNone) return true;
        if (t.group == kNone) return false;
        const std::uint32_t e = groups_[t.group].used_by[i];
        return e != kNone && t.maturity > expo_[e];
    }

    template <class T>
    static T required(const Csa& c, const T& v) {
        return aad::positive_part(T(v - c.threshold_cpty)) - aad::positive_part(T(-v - c.threshold_own)) +
               c.independent_amount;
    }
    static double required_slope(const Csa& c, double v) {
        return (v > c.threshold_cpty ? 1.0 : 0.0) + (-v > c.threshold_own ? 1.0 : 0.0);
    }

    // ===========================================================================
    //  Passada 1: simula, precifica, aplica o CSA e acumula. Devolve as medidas do cenário.
    // ===========================================================================
    bool from_csa() const { return cfg_.funding_collateral == FundingCollateral::FromCsa; }
    std::size_t fund_set(std::size_t ns) const { return cfg_.funding == FundingScope::Portfolio ? 0 : ns; }
    // Parte do saldo que abate o funding, e a sua derivada
    double fund_slope(const Group& g, double held) const {
        return from_csa() && (g.csa.rehypothecation || held < 0.0) ? 1.0 : 0.0;
    }

    // Peso do mundo n em t_i. grad[p]: derivada em ln da sobrevivência de cada referência simulada
    template <class T>
    T path_weight(const Work<T>& w, std::size_t n, std::size_t e, std::size_t i, std::array<double, 3>* grad = nullptr) const {
        const auto& paths = worlds_[n].paths;
        T q(1.0);
        std::array<double, 3> f{1.0, 1.0, 1.0}, d{};
        for (std::size_t p = 0; p < paths.size(); ++p) {
            const T s = aad::exp(paths[p].common[e] - w.lnBp[paths[p].proj * nodes_.size() + i]);
            q = q * (paths[p].gone ? T(1.0 - s) : s);
            f[p] = paths[p].gone ? 1.0 - value_of(s) : value_of(s), d[p] = paths[p].gone ? -value_of(s) : value_of(s);
        }
        if (grad)
            for (std::size_t p = 0; p < paths.size(); ++p) {
                (*grad)[p] = d[p];
                for (std::size_t o = 0; o < paths.size(); ++o)
                    if (o != p) (*grad)[p] *= f[o];
            }
        return q;
    }

    template <class T>
    std::array<T, kMeasures> forward_t(Work<T>& w, std::size_t scenario, Acc* acc, PathAdjoint* pa, PathDump* dump,
                                       float* pfe) const {
        const std::size_t N = sets_.size(), G = groups_.size(), K = trades_.size(), U = n_fund_;
        std::array<T, kMeasures> xva{};
        std::vector<T> fund(U);
        // o termo de fronteira só existe no gradiente: sem ele, nada a guardar
        const bool boundary = boundary_on() && (pa || std::is_same_v<T, aad::Number>);
        if (boundary) {
            w.margin.assign(expo_.size() * G, {});
            w.net.assign(expo_.size() * N, 0.0);
            w.fnet.assign(expo_.size() * U, 0.0);
            w.disc.assign(expo_.size(), 0.0);
        }
        w.weight.assign(N, T(1.0));
        if (boundary) w.path.assign(expo_.size() * N, 1.0);
        if (dump) {
            dump->scenario = scenario;
            dump->z = w.z;
            dump->mtm.assign(expo_.size() * N, 0.0);
            dump->exposure.assign(expo_.size() * N, 0.0);
            dump->margin.assign(expo_.size() * G, {});
            dump->t.assign(t_.begin(), t_.begin() + static_cast<std::ptrdiff_t>(expo_.size()));
            for (std::size_t i = 0; i < nodes_.size(); ++i) dump->t_node.push_back(node_time(i));
        }
        for (std::size_t i = 0; i < nodes_.size(); ++i) {
            if (i) advance(w, i - 1);
            if (i + 1 == nodes_.size()) break;  // no último nó todos os trades já venceram
            discount_factors(w, i);
            for (std::uint32_t j : fixing_at_[i]) w.lnR[j] = log_growth(w, j, i);
            T* row = &w.ring[(i % ring_) * K];
            for (std::size_t k = 0; k < K; ++k) {
                row[k] = needed(k, i) ? price(w, k, i) : T(0.0);
                if (trades_[k].alive != kNone) row[k] = row[k] * alive_[trades_[k].alive + i];
            }
            if (i == 0)
                for (std::size_t g = 0; g < G; ++g) {
                    T v(0.0);
                    for (std::uint32_t k : groups_[g].trades) v += row[k];
                    w.held[g] = groups_[g].balance ? T(*groups_[g].balance) : required(groups_[g].csa, v);
                    if (pa) pa->slope0[g] = groups_[g].balance ? 0.0 : required_slope(groups_[g].csa, value_of(v));
                }
            if (i == 0 && boundary) w.init = w.held;
            const std::uint32_t e = expo_of_node_[i];
            if (e == kNone) continue;
            const T D = aad::exp(-w.lnB[i]);
            const double dv = value_of(D);
            Vec here{};  // valor desta data em cada medida: d/dlnB = -valor
            // `raw`: o valor do mundo n sem o peso dele. A derivada do peso vai para a hazard acumulada: d ln S = -d G
            auto weigh = [&](std::size_t n, const Vec& raw) {
                if (!pa || !acc || worlds_[n].paths.empty()) return;
                std::array<double, 3> dq{};
                path_weight(w, n, e, i, &dq);
                for (std::size_t p = 0; p < worlds_[n].paths.size(); ++p) {
                    const auto& q = worlds_[n].paths[p];
                    axpy4(acc->G[q.curve * nodes_.size() + i], raw, -dq[p]);
                    if (pa->vega) axpy4(pa->vega->lnBp[q.proj * nodes_.size() + i], raw, -dq[p]);
                }
            };
            std::fill(fund.begin(), fund.end(), T(0.0));
            for (std::size_t g = 0; g < G; ++g) {
                if (dump) record_margin(w, g, e, dump->margin[e * G + g]);
                margin_call(w, g, e, pa, boundary);
                if (dump) dump->margin[e * G + g].after = value_of(w.held[g]);
            }
            std::size_t g = 0;
            for (std::size_t n = 0; n < N; ++n) {
                const std::size_t en = e * N + n;
                const bool weighted = !worlds_[n].paths.empty();
                if (weighted) w.weight[n] = path_weight(w, n, e, i);
                const T Dn = weighted ? T(D * w.weight[n]) : D;
                const double dn = weighted ? value_of(Dn) : dv;
                if (boundary && weighted) w.path[en] = value_of(w.weight[n]);
                Vec raw{};
                T V(0.0);
                for (std::uint32_t k = ns_begin_[n]; k < ns_begin_[n + 1]; ++k)
                    if (trades_[k].maturity > i) {
                        if (trades_[k].share == 1.0) V += row[k];
                        else V += row[k] * trades_[k].share;
                    }
                T E = V, F = V;
                for (; g < G && groups_[g].ns == n; ++g) {
                    const T& C = w.held[g];
                    const double c = value_of(C), s = c > 0.0 ? wt_.rec[en] : wt_.post[en];
                    E -= C;
                    if (fund_slope(groups_[g], c) != 0.0) F -= C;
                    if (c != 0.0 && s != 0.0) {  // C > 0: custo s_rec C;  C < 0: ganho -s_post |C|
                        xva[kCol] += Dn * C * s;
                        here[kCol] += dn * c * s, raw[kCol] += dv * c * s;
                    }
                    if (acc) (c > 0.0 ? acc->rec : acc->post)[en] += dn * std::fabs(c);
                }
                fund[fund_set(n)] += F;
                const double ev = value_of(E), pos = std::max(ev, 0.0), neg = std::max(-ev, 0.0);
                if (ev > 0.0) xva[kCva] += Dn * E * wt_.cva[en];
                if (ev < 0.0 && wt_.dva[en] != 0.0) xva[kDva] -= Dn * E * wt_.dva[en];
                here[kCva] += dn * pos * wt_.cva[en], raw[kCva] = dv * pos * wt_.cva[en];
                here[kDva] += dn * neg * wt_.dva[en], raw[kDva] = dv * neg * wt_.dva[en];
                if (weighted) weigh(n, raw);
                if (boundary) w.net[en] = ev;
                if (pa) {
                    Vec& a = pa->wV[en];
                    a[kCva] = ev > 0.0 ? dn * wt_.cva[en] : 0.0;
                    a[kDva] = ev < 0.0 ? -dn * wt_.dva[en] : 0.0;
                }
                if (acc) {
                    acc->epe[en] += dn * pos;
                    acc->ene[en] += dn * neg;
                }
                if (pfe && nodes_[i] % kDaysPerBucket == 0)
                    pfe[(n * n_pfe_ + static_cast<std::size_t>(nodes_[i] / kDaysPerBucket)) * cfg_.n_paths + scenario] =
                        static_cast<float>(pos);
                if (dump) {
                    dump->mtm[en] = value_of(V);
                    dump->exposure[en] = ev;
                }
            }
            for (std::size_t u = 0; u < U; ++u) {
                const double f = value_of(fund[u]), s = f > 0.0 ? wt_.borrow[e * U + u] : wt_.lend[e * U + u];
                const bool weighted = cfg_.funding == FundingScope::NettingSet && !worlds_[u].paths.empty();
                const double dn = weighted ? dv * value_of(w.weight[u]) : dv;
                xva[kFva] += (weighted ? T(D * w.weight[u]) : D) * fund[u] * s;  // F > 0: custo s_b F;  F < 0: benefício -s_l |F|
                here[kFva] += dn * f * s;
                if (weighted) {
                    Vec raw{};
                    raw[kFva] = dv * f * s;
                    weigh(u, raw);
                }
                if (boundary) w.fnet[e * U + u] = f;
                if (pa) pa->wF[e * U + u] = dn * s;
                if (acc) (f > 0.0 ? acc->epeF : acc->eneF)[e * U + u] += dn * std::fabs(f);
            }
            if (boundary) w.disc[e] = dv;
            if (pa) {
                for (g = 0; g < G; ++g) {  // peso direto do saldo: dE/dC = -1, dF/dC = -fund_slope
                    const std::size_t en = e * N + groups_[g].ns;
                    const double c = value_of(w.held[g]);
                    Vec& a = pa->wC[e * G + g];
                    a[kCva] = -pa->wV[en][kCva];
                    a[kDva] = -pa->wV[en][kDva];
                    a[kFva] = -pa->wF[e * U + fund_set(groups_[g].ns)] * fund_slope(groups_[g], c);
                    a[kCol] = dv * value_of(w.weight[groups_[g].ns]) * (c > 0.0 ? wt_.rec[en] : c < 0.0 ? wt_.post[en] : 0.0);
                }
                if (acc)
                    for (std::size_t m = 0; m < kMeasures; ++m) acc->G[num_ * nodes_.size() + i][m] -= here[m];
                if (pa->vega) axpy4(pa->vega->lnB[i], here, -1.0);
            }
        }
        if (boundary) boundary_terms(w, pa, xva);
        if (dump) {
            for (const T& x : w.lnB) dump->log_b.push_back(value_of(x));
            for (std::size_t x = 0; x < mkt_.scalars.size(); ++x)
                for (std::size_t i = 0; scalar_on_[x] && i < nodes_.size(); ++i)
                    dump->spots.push_back(value_of(w.S[x * nodes_.size() + i]));
            // quem lê o dump só conhece os netting sets de verdade: ficam os mundos em que todas as referências vivem
            for (auto* v : {&dump->mtm, &dump->exposure}) {
                for (std::size_t e = 0; N > book_.size() && e < expo_.size(); ++e)
                    for (std::size_t s = 0; s < book_.size(); ++s) (*v)[e * book_.size() + s] = (*v)[e * N + s];
                v->resize(expo_.size() * book_.size());
            }
            dump->cva = value_of(xva[kCva]);
            dump->dva = value_of(xva[kDva]);
            dump->fva = value_of(xva[kFva]);
            dump->colva = value_of(xva[kCol]);
        }
        return xva;
    }
    Vec forward(Work<double>& w, std::size_t scenario, Acc* acc, PathAdjoint* pa, PathDump* dump,
                                      float* pfe = nullptr) const {
        return forward_t(w, scenario, acc, pa, dump, pfe);
    }

    // Chamada de margem do grupo g na data de exposição e, com o MtM de t - MPOR dos
    // trades ainda vivos em t (sem isso, cada vencimento vira um pico falso).
    template <class T>
    void margin_call(Work<T>& w, std::size_t g, std::size_t e, PathAdjoint* pa, bool boundary) const {
        const Group& gr = groups_[g];
        const std::size_t G = groups_.size();
        double slope = 0.0, carry = 1.0;
        const T* row = gr.lag[e] != kNone ? &w.ring[(gr.lag[e] % ring_) * trades_.size()] : nullptr;
        T v(0.0);
        bool alive = false;
        for (std::uint32_t k : gr.trades) {
            if (trades_[k].maturity <= expo_[e]) continue;
            alive = true;
            if (row) v += row[k];
        }
        if (!alive) {  // tudo venceu: o colateral volta
            w.held[g] = T(0.0);
            carry = 0.0;
        } else if (row && gr.can_call[e]) {
            const T req = required(gr.csa, v);
            const double delta = value_of(req) - value_of(w.held[g]);
            const double mta = delta > 0.0 ? gr.csa.mta_cpty : gr.csa.mta_own;
            const double width = cfg_.mta_smooth * mta;
            if (cfg_.mta_method == MtaMethod::Trigger && std::fabs(std::fabs(delta) - mta) < 0.5 * width) {
                // saldo += g(|d|) A,  A = d (ou d arredondado, constante por partes)
                const T d = req - w.held[g];
                const T x = ((delta > 0.0 ? d : T(-d)) - mta) / width + 0.5;
                const T s = x * x * (3.0 - 2.0 * x);
                const double xv = value_of(x), ds = 6.0 * xv * (1.0 - xv) / width * (delta > 0.0 ? 1.0 : -1.0);
                double q = 0.0;  // d(g A)/dd
                if (gr.csa.rounding > 0.0) {
                    const double A = std::round(delta / gr.csa.rounding) * gr.csa.rounding;
                    w.held[g] = w.held[g] + s * A;
                    q = ds * A;
                } else {
                    w.held[g] = w.held[g] + s * d;
                    q = ds * delta + value_of(s);
                }
                slope = q * required_slope(gr.csa, value_of(v));
                carry = 1.0 - q;
                store_margin(pa, e * G + g, slope, carry);
                return;
            }
            const bool small = (delta > 0.0 && delta < gr.csa.mta_cpty) || (delta < 0.0 && -delta < gr.csa.mta_own);
            if (small) {
                // saldo fica: a derivada segue pelo saldo antigo
            } else if (gr.csa.rounding > 0.0) {  // degrau: derivada pathwise nula em V
                w.held[g] = w.held[g] + std::round(delta / gr.csa.rounding) * gr.csa.rounding;
            } else {
                w.held[g] = req;
                slope = required_slope(gr.csa, value_of(v));
                carry = 0.0;
            }
        }
        store_margin(pa, e * G + g, slope, carry);
        if (boundary) {
            auto& m = w.margin[e * G + g];
            m.v = v;
            m.call_date = alive && row && gr.can_call[e];
            m.dead = !alive;
            m.after = value_of(w.held[g]);
        }
    }

    // Só para o dump: classifica a chamada que margin_call vai fazer
    template <class T>
    void record_margin(const Work<T>& w, std::size_t g, std::size_t e, MarginCall& m) const {
        const Group& gr = groups_[g];
        m.before = value_of(w.held[g]);
        bool alive = false;
        for (std::uint32_t k : gr.trades) {
            if (trades_[k].maturity <= expo_[e]) continue;
            alive = true;
            if (gr.lag[e] != kNone) m.v_lag += value_of(w.ring[(gr.lag[e] % ring_) * trades_.size() + k]);
        }
        if (!alive) {
            m.status = MarginStatus::Settled;
            return;
        }
        if (gr.lag[e] == kNone) return;
        m.required = gr.csa.required(m.v_lag);
        const double delta = m.required - m.before, mta = delta > 0.0 ? gr.csa.mta_cpty : gr.csa.mta_own;
        m.status = !gr.can_call[e]           ? MarginStatus::OffSchedule
                   : delta == 0.0            ? MarginStatus::Unchanged
                   : std::fabs(delta) < mta  ? MarginStatus::BlockedByMta
                                             : MarginStatus::Called;
    }

    static void store_margin(PathAdjoint* pa, std::size_t i, double slope, double carry) {
        if (!pa) return;
        pa->slope[i] = slope;
        pa->carry[i] = carry;
    }
    bool boundary_on() const { return cfg_.mta_smooth > 0.0 && cfg_.mta_method == MtaMethod::Boundary; }

    // Saldo do grupo g no caminho com MTA (1 + s): chama se |d| / MTA > level. Devolve os XVAs do
    // caminho (a menos de uma constante; só o que depende do saldo) e a chamada feita com o menor |d| / MTA: subindo o
    // MTA, é a primeira a deixar de ocorrer.
    struct Replay {
        Vec xva{};
        double level = 1e300;                    // |d| / MTA dessa chamada
        double sign_over_mta = 0.0;
        std::size_t e = 0, source = kNone;       // data dela, e a da última chamada antes (kNone: saldo inicial)
    };
    template <class T>
    Replay replay(const Work<T>& w, std::size_t g, double level) const {
        const std::size_t G = groups_.size(), N = sets_.size();
        const Csa& c = groups_[g].csa;
        Replay r;
        double held = value_of(w.init[g]);
        std::size_t source = kNone;
        for (std::size_t e = 0; e < expo_.size(); ++e) {
            const auto& m = w.margin[e * G + g];
            if (m.dead) {
                held = 0.0;
            } else if (m.call_date) {
                const double req = required(c, value_of(m.v)), d = req - held;
                const double mta = d > 0.0 ? c.mta_cpty : c.mta_own;
                const double ratio = mta > 0.0 ? std::fabs(d) / mta : 1e300;
                if (ratio > level) {
                    if (ratio < r.level) {
                        r.level = ratio;
                        r.sign_over_mta = (d > 0.0 ? 1.0 : -1.0) / mta;
                        r.e = e;
                        r.source = source;
                    }
                    if (c.rounding > 0.0) {
                        held += std::round(d / c.rounding) * c.rounding;  // a derivada segue pelo saldo antigo
                    } else {
                        held = req;
                        source = e;
                    }
                }
            }
            const std::size_t s = e * N + groups_[g].ns, u = e * n_fund_ + fund_set(groups_[g].ns);
            const double E = w.net[s] + m.after - held;
            const double D = w.disc[e] * w.path[s];
            r.xva[kCva] += D * wt_.cva[s] * std::max(E, 0.0);
            r.xva[kDva] += D * wt_.dva[s] * std::max(-E, 0.0);
            r.xva[kCol] += D * held * (held > 0.0 ? wt_.rec[s] : wt_.post[s]);
            if (from_csa()) {
                const double F = w.fnet[u] + m.after * fund_slope(groups_[g], m.after) - held * fund_slope(groups_[g], held);
                r.xva[kFva] += D * F * (F > 0.0 ? wt_.borrow[u] : wt_.lend[u]);
            }
        }
        return r;
    }

    template <class T>
    void boundary_terms(const Work<T>& w, PathAdjoint* pa, std::array<T, kMeasures>& xva) const {
        const std::size_t G = groups_.size();
        const double width = cfg_.mta_smooth;
        if (pa) {
            std::fill(pa->jump.begin(), pa->jump.end(), Vec{});
            std::fill(pa->jump0.begin(), pa->jump0.end(), Vec{});
        }
        for (std::size_t g = 0; g < G; ++g) {
            const Csa& c = groups_[g].csa;
            if (c.mta_cpty == 0.0 && c.mta_own == 0.0) continue;
            Replay below = replay(w, g, 1.0 - 0.5 * width);
            while (below.level < 1.0 + 0.5 * width) {
                const Replay above = replay(w, g, below.level);
                const double x = (below.level - 1.0) / width + 0.5;
                const double kernel = 6.0 * x * (1.0 - x) / width * below.sign_over_mta;
                Vec q;
                for (std::size_t m = 0; m < kMeasures; ++m) q[m] = kernel * (below.xva[m] - above.xva[m]);
                // dd = d exigido(V_lag da chamada) - d saldo, e o saldo é o exigido na chamada anterior.
                // Na fita: um termo de valor zero e derivada q dd.
                auto add = [&]([[maybe_unused]] const T& v, double slope, Vec* out) {
                    for (std::size_t m = 0; m < kMeasures; ++m) {
                        const double k = q[m] * slope;
                        if (k == 0.0) continue;
                        if (out) (*out)[m] += k;
                        if constexpr (std::is_same_v<T, aad::Number>) xva[m] += (v - v.value()) * k;
                    }
                };
                auto add_lag = [&](std::size_t e, double sign) {
                    const T& v = w.margin[e * G + g].v;
                    add(v, sign * required_slope(c, value_of(v)), pa ? &pa->jump[e * G + g] : nullptr);
                };
                add_lag(below.e, 1.0);
                if (below.source != kNone)
                    add_lag(below.source, -1.0);
                else
                    add(w.init[g], -1.0, pa ? &pa->jump0[g] : nullptr);
                below = above;
            }
        }
    }

    // ===========================================================================
    //  Passada 2 do híbrido: o mesmo caminho, agora com o peso de cada V_k(t_i)
    // ===========================================================================
    // Espalha os pesos de todos os trades na data i. Devolve false se nenhum tinha peso.
    bool scatter_date(Work<double>& w, const PathAdjoint& pa, std::size_t i, Acc& A) const {
        const std::size_t N = sets_.size(), G = groups_.size();
        const std::uint32_t e = expo_of_node_[i];
        bool ready = false;
        for (std::size_t k = 0; k < trades_.size(); ++k) {
            const TradeC& t = trades_[k];
            if (t.maturity <= i) continue;
            Vec wt{};
            if (e != kNone) {
                wt = pa.wV[e * N + t.ns];
                wt[kFva] = pa.wF[e * n_fund_ + fund_set(t.ns)];
                for (double& x : wt) x *= t.share;
            }
            auto add = [&](const Vec& v) {
                for (std::size_t m = 0; m < kMeasures; ++m) wt[m] += v[m];
            };
            if (t.group != kNone) {
                const std::uint32_t u = groups_[t.group].used_by[i];
                if (u != kNone && t.maturity > expo_[u]) add(pa.wLag[u * G + t.group]);
                if (i == 0) add(pa.wInit[t.group]);
            }
            if (wt == Vec{}) continue;
            if (t.alive != kNone)
                for (double& x : wt) x *= alive_[t.alive + i];
            if (!ready) {
                discount_factors(w, i);
                ready = true;
            }
            scatter(w, k, i, wt, A, pa.vega.get());
        }
        return ready;
    }
    void scatter_path(Work<double>& w, const PathAdjoint& pa, Acc& A) const {
        for (std::size_t i = 0; i + 1 < nodes_.size(); ++i) {
            if (i) advance(w, i - 1);
            scatter_date(w, pa, i, A);
        }
    }

    // Com vega: do último nó para o primeiro, a partir do estado em que a passada 1 terminou
    // (lnB e S de todas as datas ainda estão em w; só f é desfeito).
    void scatter_path_back(Work<double>& w, const PathAdjoint& pa, Acc& A) const {
        VegaPath& p = *pa.vega;
        const std::size_t N = nodes_.size(), C = mkt_.curves.size(), X = mkt_.scalars.size();
        for (std::size_t k = 0; k < trades_.size(); ++k) w.first[k] = trades_[k].f1;
        for (std::size_t i = N - 1; i-- > 0;) {
            const double dt = (nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear);
            const std::size_t i0 = static_cast<std::size_t>(nodes_[i] / kDaysPerBucket), n = Mact_ - i0;
            shocks(w, i);
            // 1. o choque e o drift do passo i, contra o adjunto de f(t_{i+1}); e desfaz o passo
            for (std::size_t c = 0; c < C; ++c) {
                if (!curve_on_[c] || mkt_.curves[c].derived()) continue;
                const Vec* bf = &p.f[c * Mact_ + i0];
                Vec* bm = &A.mu[mu_begin_[c] + mu_offset(c, i)];
                for (std::size_t d = 1; d < n; ++d) axpy4(bm[d], bf[d], dt);
                for (std::size_t k = 0; k < mkt_.curves[c].vol.size(); ++k) {
                    Vec* bs = &A.vol[vol_begin_[c] + k * Mact_];
                    const double wk = w.W[fac_curve_[c] + k];
                    for (std::size_t d = 1; d < n; ++d) axpy4(bs[d], bf[d], wk);
                }
                increments(w, c, i, n, dt);
                double* f = w.f[c].data() + i0;
                for (std::size_t d = 1; d < n; ++d) f[d] -= w.inc[d];
            }
            // 2. ln B e ln S acumulam a taxa curta f[i0](t_i) no passo i
            axpy4(p.sumB, p.lnB[i + 1], 1.0);
            p.lnB[i + 1] = Vec{};
            axpy4(p.f[num_ * Mact_ + i0], p.sumB, dt);
            for (std::size_t q = 0; q < proj_.size(); ++q) {
                axpy4(p.sumBp[q], p.lnBp[q * N + i + 1], 1.0);
                p.lnBp[q * N + i + 1] = Vec{};
                axpy4(p.f[mkt_.base_of(proj_[q]) * Mact_ + i0], p.sumBp[q], dt);
            }
            for (std::size_t x = 0; x < X; ++x) {
                if (!scalar_on_[x]) continue;
                Vec& s = p.sumS[x];
                axpy4(s, p.lnS[x * N + i + 1], 1.0);
                p.lnS[x * N + i + 1] = Vec{};
                axpy4(A.sig[sig_begin_[x] + seg_at_[x * N + i]], s, w.W[fac_scalar_[x]] - step_sigma(x, i) * dt);
                if (mkt_.scalars[x].drift.rate_differential) {
                    axpy4(p.f[mkt_.base_of(dom_[x]) * Mact_ + i0], s, dt);
                    axpy4(p.f[mkt_.base_of(for_[x]) * Mact_ + i0], s, -dt);
                }
            }
            // 3. os preços em t_i, e os títulos deles viram adjunto dos baldes
            for (std::size_t k = 0; k < trades_.size(); ++k)
                while (w.first[k] > trades_[k].f0 && flows_[w.first[k] - 1].pay > i) --w.first[k];
            bool bonds = scatter_date(w, pa, i, A);
            for (std::uint32_t j : fixing_at_[i]) {  // as taxas Term fixadas aqui, com o peso de todas as datas depois
                axpy4(p.lnP[floats_[j].s_end], p.lnR[j], -1.0);
                if (floats_[j].start > i) axpy4(p.lnP[floats_[j].s_start], p.lnR[j], 1.0);
                p.lnR[j] = Vec{};
                bonds = true;
            }
            if (bonds) bonds_to_buckets(p, i);
        }
        for (std::size_t q = 0; q < proj_.size(); ++q) p.lnBp[q * N] = p.sumBp[q] = Vec{};
        p.lnB[0] = p.sumB = Vec{};
        for (std::size_t x = 0; x < X; ++x) p.lnS[x * N] = p.sumS[x] = Vec{};
        std::fill(p.f.begin(), p.f.end(), Vec{});
    }
    // d ln P_c(t_i,T) / d f_c[j] = - (tempo do balde j dentro de [t_i,T])
    void bonds_to_buckets(VegaPath& p, std::size_t i) const {
        const std::size_t i0 = static_cast<std::size_t>(nodes_[i] / kDaysPerBucket);
        const double th = (nodes_[i] % kDaysPerBucket) / double(kDaysPerYear);
        for (std::size_t c = 0; c < mkt_.curves.size(); ++c) {
            std::size_t s = slot_begin_[c + 1];
            if (s == slot_begin_[c] || slots_[s - 1].node <= i) continue;
            Vec* bf = &p.f[mkt_.base_of(c) * Mact_];
            Vec beyond{};  // títulos que vencem depois do balde j
            for (std::size_t j = slots_[s - 1].bucket + 1; j-- > i0;) {
                const double lo = j == i0 ? th : 0.0;
                if (j < Mact_) axpy4(bf[j], beyond, -(1.0 / 12.0 - lo));
                for (; s > slot_begin_[c] && slots_[s - 1].bucket == j && slots_[s - 1].node > i; --s) {
                    Vec& v = p.lnP[s - 1];
                    if (j < Mact_) axpy4(bf[j], v, -(slots_[s - 1].theta - lo));
                    axpy4(beyond, v, 1.0);
                    v = Vec{};
                }
            }
        }
    }

    // ===========================================================================
    //  AAD completo: entradas | MARCA | um caminho por vez (simulação + preço + CSA)
    // ===========================================================================
    struct TapeInputs {
        std::vector<std::vector<aad::Number>> curve;
        std::vector<aad::Number> S0, lnS0;
        TapeVol vol;
        std::vector<aad::Number> edge;
        TapeInputs(const GenericEngine& e, const State& s) : curve(e.mkt_.curves.size()), S0(s.scalar.size()), lnS0(S0) {
            for (std::size_t c = 0; c < curve.size(); ++c)
                for (std::size_t j = 0; e.curve_on_[c] && j < e.Mact_; ++j) {
                    curve[c].emplace_back(s.curve[c][j]);
                    curve[c].back().put_on_tape();
                }
            for (std::size_t x = 0; x < S0.size(); ++x)
                if (e.scalar_on_[x]) {
                    S0[x] = aad::Number(s.scalar[x]);
                    S0[x].put_on_tape();
                    lnS0[x] = aad::log(S0[x]);
                }
            auto edges = [&](auto&& var) {
                edge = e.exercise_edges<aad::Number>([&](std::size_t c, std::size_t j) { return e.mkt_.curves[c].derived() ? curve[e.mkt_.base_of(c)][j] + curve[c][j] : aad::Number(curve[c][j]); }, var);
            };
            if (!e.cfg_.vega) {
                edges([&](std::size_t x, int a, int b) { return aad::Number(e.price_variance(x, a, b)); });
                return;
            }
            for (std::size_t c = 0; c < curve.size(); ++c) {
                const auto& cv = e.mkt_.curves[c];
                vol.vol.curve.emplace_back();
                for (const auto& row : cv.vol) {
                    auto& v = vol.vol.curve.back().emplace_back(row.begin(), row.end());
                    for (std::size_t d = 1; e.curve_on_[c] && d < e.Mact_; ++d) v[d].put_on_tape();
                }
            }
            for (const auto& x : e.mkt_.scalars) {
                vol.vol.scalar.emplace_back(x.vol);
                vol.vol.scalar.back().put_on_tape();
                auto& g = vol.vol.sigma.emplace_back();
                for (double q : x.vol_shape.values) g.push_back(vol.vol.scalar.back() * q);
                if (g.empty()) g.push_back(vol.vol.scalar.back());
            }
            for (std::size_t c = 0; c < curve.size(); ++c) {
                const auto& cv = e.mkt_.curves[c];
                if (!e.curve_on_[c] || cv.derived())
                    vol.mu.emplace_back();
                else if (cv.drift == CurveDrift::Provided)
                    vol.mu.emplace_back(cv.mu.begin(), cv.mu.end());
                else
                    vol.mu.push_back(e.drift_of<aad::Number>(c, vol.vol));
            }
            for (const auto& l : e.logs_) vol.K.push_back(e.log_convexity<aad::Number>(e.mkt_, l.terms, vol.vol));
            for (const auto& q : e.covs_) {
                vol.cov.push_back(e.rate_cov<aad::Number>(e.mkt_, q, vol.vol));
                if (q.kind == FlowKind::Scalar)
                    for (auto& c : vol.cov.back()) c = aad::exp(aad::Number(-c));
            }
            for (const auto& r : e.ratios_) vol.ratio.push_back(e.ratio_var<aad::Number>(r, e.mkt_, vol.vol.sigma, vol.vol.sigma, r.cov == kNone ? nullptr : &vol.cov[r.cov]));
            for (const auto& q : e.caplets_) vol.rate.push_back(e.rate_variance<aad::Number>(e.mkt_, q, vol.vol.curve[q.c]));
            for (const auto& q : e.forwards_) vol.fwd.push_back(e.forward_variance<aad::Number>(e.mkt_, q.x, q.end, vol.vol));
            for (const auto& d : e.dailies_) vol.daily.push_back(e.daily_var<aad::Number>(d, e.mkt_, vol.vol.sigma, vol.vol.sigma, d.cov == kNone ? nullptr : &vol.cov[d.cov]));
            edges([&](std::size_t x, int a, int b) { return e.variance(vol.vol.sigma[x], x, a, b); });
        }
    };

    struct TapeRunner {
        const GenericEngine& e;
        aad::Tape tape;
        aad::TapeScope scope;
        TapeInputs in;
        Work<aad::Number> w;
        TapeRunner(const GenericEngine& en, const State& s) : e(en), scope(tape), in(en, s), w(en) {
            if (e.cfg_.vega) w.tv = &in.vol;
            w.edge = in.edge;
            tape.set_mark();
        }

        Vec path(std::size_t s, Acc& acc) {
            tape.rewind_to_mark();
            e.draw(w, s);
            for (std::size_t c = 0; c < in.curve.size(); ++c)
                if (e.curve_on_[c]) (e.mkt_.curves[c].derived() ? w.spread[c] : w.f[c]) = in.curve[c];
            w.lnS = in.lnS0;
            e.reset(w);
            auto xva = e.forward_t(w, s, &acc, nullptr, nullptr, nullptr);
            Vec v;
            for (std::size_t m = 0; m < kMeasures; ++m) {
                harvest(xva[m], m, acc.tape);
                v[m] = xva[m].value();
            }
            return v;
        }
        // Uma passada reversa por medida; os adjuntos antes da marca vão para o acumulador do lote
        void harvest(aad::Number& y, std::size_t m, std::vector<Vec>& out) {
            if (out.size() < tape.mark()) out.resize(tape.mark(), Vec{});
            if (!y.active()) return;
            tape.reset_adjoints();
            y.adjoint() = 1.0;
            tape.propagate_to_mark();
            for (std::size_t i = 0; i < out.size(); ++i) out[i][m] += tape.adjoint(static_cast<aad::Index>(i));
        }
    };

    // ===========================================================================
    //  Fechamento
    // ===========================================================================
    void pfe_alloc(GenericResult& r) const {
        for (std::size_t m = 0; m < n_pfe_; ++m) r.t_pfe.push_back(m / 12.0);
    }

    // G_c(nó) -> f0: dG(m)/df0[b] = tempo do balde b antes de t_m.  Derivada -> base + spread.
    State from_nodes(const std::vector<Vec>& G, const std::vector<Vec>& X, std::size_t m, const State& s0,
                     double scale) const {
        State g = zero_state();
        const std::size_t N = nodes_.size();
        for (std::size_t c = 0; c < mkt_.curves.size(); ++c) {
            if (!curve_on_[c]) continue;
            std::vector<double> d(Mact_, 0.0);
            double full = 0.0;  // soma dos nós que já cobrem o balde inteiro
            std::size_t n = N;
            for (std::size_t b = Mact_; b-- > 0;) {
                const int lo = static_cast<int>(b) * kDaysPerBucket, hi = lo + kDaysPerBucket;
                double part = 0.0;
                for (; n > 0 && nodes_[n - 1] > lo; --n) {
                    if (nodes_[n - 1] >= hi)
                        full += G[c * N + n - 1][m];
                    else
                        part += G[c * N + n - 1][m] * (nodes_[n - 1] - lo);
                }
                d[b] = (full * kDaysPerBucket + part) / kDaysPerYear * scale;
                for (std::size_t j = n; j < N && nodes_[j] < hi; ++j) full += G[c * N + j][m];
            }
            for (std::size_t b = 0; b < Mact_; ++b) {
                g.curve[c][b] += d[b];
                if (mkt_.curves[c].derived()) g.curve[mkt_.base_of(c)][b] += d[b];
            }
        }
        for (std::size_t x = 0; x < X.size(); ++x)
            if (scalar_on_[x]) g.scalar[x] = X[x][m] / s0.scalar[x] * scale;
        return g;
    }

    State from_tape(const std::vector<Vec>& adj, std::size_t m, const State& s0, double scale, VolState* vega) const {
        aad::Tape tape;
        aad::TapeScope scope(tape);
        TapeInputs in(*this, s0);
        tape.set_mark();
        for (std::size_t i = 0; i < adj.size(); ++i) tape.adjoint(static_cast<aad::Index>(i)) = adj[i][m];
        tape.propagate_mark_to_start();
        State g = zero_state();
        for (std::size_t c = 0; c < in.curve.size(); ++c)
            for (std::size_t j = 0; j < in.curve[c].size(); ++j) g.curve[c][j] = in.curve[c][j].adjoint() * scale;
        for (std::size_t x = 0; x < in.S0.size(); ++x)
            if (scalar_on_[x]) g.scalar[x] = in.S0[x].adjoint() * scale;
        if (cfg_.vega) {
            *vega = zero_vols();
            for (std::size_t c = 0; c < vega->curve.size(); ++c)
                for (std::size_t k = 0; curve_on_[c] && k < vega->curve[c].size(); ++k)
                    for (std::size_t d = 1; d < Mact_; ++d) vega->curve[c][k][d] = in.vol.vol.curve[c][k][d].adjoint() * scale;
            for (std::size_t x = 0; x < vega->scalar.size(); ++x) {
                vega->scalar[x] = in.vol.vol.scalar[x].adjoint() * scale;
                for (std::size_t b = 0; b < vega->sigma[x].size(); ++b) vega->sigma[x][b] = in.vol.vol.sigma[x][b].adjoint() * scale;
            }
        }
        return g;
    }

    void finish(GenericResult& r, const Acc& a, SensMode mode, const State& s0, std::size_t draws,
                std::vector<float>& pfe) const {
        const std::size_t E = expo_.size(), N = sets_.size();
        const double n = static_cast<double>(cfg_.n_paths), nd = static_cast<double>(draws);
        r.t = t_;
        const std::size_t S = book_.size();
        // Média entre os mundos. epe: a que o default do cliente encontra; as outras: com o cliente vivo.
        auto mix = [&](const std::vector<double>& v, std::size_t s, std::size_t e, bool cva) {
            double x = v[e * N + s] * (cva ? worlds_[s].cva : worlds_[s].other)[e];
            for (std::size_t k = S; k < N; ++k)
                if (worlds_[k].book == s) x += v[e * N + k] * (cva ? worlds_[k].cva : worlds_[k].other)[e];
            return x / n;
        };
        for (std::size_t s = 0; s < S; ++s) {
            NettingSetResult o;
            o.id = book_[s].id;
            for (std::size_t e = 0; e < E; ++e) {
                o.epe.push_back(mix(a.epe, s, e, true));
                o.ene.push_back(mix(a.ene, s, e, false));
                o.col_rec.push_back(mix(a.rec, s, e, false));
                o.col_post.push_back(mix(a.post, s, e, false));
            }
            for (std::size_t m = 0; !pfe.empty() && m < n_pfe_; ++m) {
                float* b = &pfe[(s * n_pfe_ + m) * cfg_.n_paths];
                const auto q = std::min(cfg_.n_paths - 1, static_cast<std::size_t>(cfg_.pfe_quantile * n));
                std::nth_element(b, b + q, b + cfg_.n_paths);
                o.pfe.push_back(b[q]);
            }
            r.sets.push_back(std::move(o));
        }
        const bool port = cfg_.funding == FundingScope::Portfolio;
        for (std::size_t u = 0; u < (port ? 1 : S); ++u) {
            FundingResult o;
            o.id = port ? "portfolio" : book_[u].id;
            for (std::size_t e = 0; e < E; ++e) {
                o.epe.push_back(port ? a.epeF[e] / n : mix(a.epeF, u, e, false));
                o.ene.push_back(port ? a.eneF[e] / n : mix(a.eneF, u, e, false));
            }
            r.funding.push_back(std::move(o));
        }
        const XvaIntegral x = integrate(r, xva_curves());
        for (std::size_t s = 0; s < S; ++s)
            r.sets[s].cva = x.sets[s].cva, r.sets[s].dva = x.sets[s].dva, r.sets[s].colva = x.sets[s].colva;
        for (std::size_t u = 0; u < r.funding.size(); ++u) {
            auto& f = r.funding[u];
            f.fca = x.funding[u].fca, f.fba = x.funding[u].fba, f.fva = x.funding[u].fva();
        }
        r.cva = x.total.cva, r.dva = x.total.dva, r.colva = x.total.colva;
        r.fca = x.total.fca, r.fba = x.total.fba, r.fva = x.total.fva();
        auto se = [&](double s1, double s2) {
            return nd > 1 ? std::sqrt(std::max(s2 / nd - (s1 / nd) * (s1 / nd), 0.0) / (nd - 1.0)) : 0.0;
        };
        double* ses[] = {&r.cva_se, &r.dva_se, &r.fva_se, &r.colva_se};
        State* grads[] = {&r.dcva, &r.ddva, &r.dfva, &r.dcolva};
        VolState* vegas[] = {&r.vcva, &r.vdva, &r.vfva, &r.vcolva};
        auto G = a.G, sig = a.sig;
        if (mode == SensMode::Hybrid && !edge_.empty()) exercise_adjoint(s0, a.edge, G, cfg_.vega ? &sig : nullptr);
        if (mode == SensMode::Hybrid && cfg_.vega) {
            auto bvol = a.vol, bsig = std::move(sig);
            for (std::size_t c = 0; c < mkt_.curves.size(); ++c)
                if (curve_on_[c] && !mkt_.curves[c].derived()) drift_adjoint(c, &a.mu[mu_begin_[c]], bvol, bsig);
            for (const auto& l : logs_) convexity_adjoint(l, &a.conv[l.begin], bvol, bsig);
            for (const auto& q : caplets_) rate_variance_adjoint(q, &a.conv[q.begin], bvol);
            for (const auto& q : covs_) rate_cov_adjoint(q, &a.conv[q.begin], bvol, bsig);
            for (const auto& q : forwards_) forward_variance_adjoint(q, &a.conv[q.begin], bvol, bsig);
            for (std::size_t m = 0; m < kMeasures; ++m) {
                VolState& v = *vegas[m] = zero_vols();
                for (std::size_t c = 0; c < v.curve.size(); ++c)
                    for (std::size_t k = 0; curve_on_[c] && k < v.curve[c].size(); ++k)
                        for (std::size_t d = 1; d < Mact_; ++d) v.curve[c][k][d] = bvol[vol_begin_[c] + k * Mact_ + d][m] / n;
                for (std::size_t s = 0; s < v.scalar.size(); ++s)
                    for (std::size_t b = 0; b < v.sigma[s].size(); ++b) {
                        const auto& q = mkt_.scalars[s].vol_shape.values;
                        v.sigma[s][b] = bsig[sig_begin_[s] + b][m] / n;
                        v.scalar[s] += v.sigma[s][b] * (q.empty() ? 1.0 : q[b]);
                    }
            }
        }
        for (std::size_t m = 0; m < kMeasures; ++m) {
            *ses[m] = se(a.m1[m], a.m2[m]);
            if (mode == SensMode::Hybrid) *grads[m] = from_nodes(G, a.X, m, s0, 1.0 / n);
            if (mode == SensMode::FullTape) *grads[m] = from_tape(a.tape, m, s0, 1.0 / n, vegas[m]);
        }
    }

    GenericMarket mkt_;
    std::vector<GenericNettingSet> book_;         // como o usuário deu
    std::vector<GenericNettingSet> sets_;         // um por mundo; sem extinguisher, igual a book_
    std::vector<World> worlds_;                   // [mundo]
    std::vector<std::vector<Role>> roles_;        // [mundo][trade]
    std::vector<std::vector<Reference>> refs_;    // [netting set]
    std::vector<double> alive_, phi_;
    std::map<std::vector<double>, std::uint32_t> phi_at_;
    FundingCurves fund_;
    GenericConfig cfg_;
    double compile_seconds_ = 0.0;

    // grade
    std::vector<int> nodes_;                   // dia de cada nó
    std::vector<std::uint32_t> node_of_day_, expo_, expo_of_node_;
    std::vector<double> t_;                    // datas de exposição + fim
    std::size_t Mact_ = 0, n_pfe_ = 0, ring_ = 1;
    // fatores
    std::size_t num_ = 0, n_active_ = 0, n_draw_ = 0;
    std::vector<bool> curve_on_, scalar_on_;
    std::vector<std::size_t> fac_curve_, fac_scalar_, dom_, for_;  // dom_ e for_: curvas do drift de cada ativo
    std::vector<std::string> factors_;
    std::vector<double> L_;
    std::vector<double> Lall_;           // só com stable_draws: Cholesky de todos os fatores do mercado
    std::vector<std::size_t> in_all_;    // posição de cada fator em Lall_
    std::size_t n_all_ = 0;
    std::vector<std::vector<double>> mu_;
    std::vector<std::size_t> vol_begin_;  // posição das vols de cada curva em Acc::vol
    std::size_t n_vol_ = 0, n_conv_ = 0;
    std::vector<double> sg_;                        // vol de cada faixa, os ativos em sequência
    std::vector<int> seg_end_;                      // dia em que cada faixa acaba
    std::vector<std::size_t> sig_begin_, mu_begin_; // posição de cada ativo em sg_ e de cada curva em Acc::mu
    std::vector<std::uint32_t> seg_at_;             // [ativo][nó]: faixa do passo que começa no nó
    struct PriceVar {
        double flat = 0.0;
        std::vector<double> sum;  // acumulada por dia; vazio: vol constante
    };
    std::vector<PriceVar> price_var_;               // [ativo], só com GenericMarket::pricing
    std::vector<std::vector<double>> wvar_;         // [ativo][dia]: variância acumulada (vazio: vol constante)
    std::size_t n_mu_ = 0;
    // trades
    std::vector<Flow> flows_;
    std::vector<AsianFlow> asians_;
    std::vector<DailyFlow> dailies_;
    std::vector<DailyVar<double>> daily_var_;
    std::vector<DailyVar<aad::Number>> daily_const_;
    std::vector<RatioFlow> ratios_;
    std::vector<RatioVar<double>> ratio_var_;
    std::vector<RatioVar<aad::Number>> ratio_const_;  // as mesmas, para a fita sem vega
    std::vector<CdiLeg> legs_;
    std::vector<FloatFlow> floats_;
    std::vector<Caplet> caplets_;
    std::vector<ForwardVar> forwards_;
    std::vector<BarrierState> barriers_;
    std::vector<double> edge_;  // exercise_edges() do estado inicial
    std::vector<LookbackState> lookbacks_;
    std::vector<RateCov> covs_;
    std::map<std::tuple<int, std::vector<std::uint32_t>, std::vector<int>, std::vector<double>, int>, std::uint32_t> cov_id_;
    std::vector<std::vector<std::uint32_t>> fixing_at_;  // por nó: FloatFlows Term que fixam nele
    std::vector<std::size_t> proj_;                      // curvas com conta própria (pernas 1D)
    std::vector<LogFlow> logs_;
    std::vector<TradeC> trades_;
    std::vector<Slot> slots_;
    std::vector<std::size_t> slot_begin_;
    std::vector<std::uint32_t> ns_begin_, trade_group_;
    std::vector<Group> groups_;
    // pesos das medidas por data
    std::size_t n_fund_ = 1;
    XvaWeights wt_;
};

// =============================================================================
//  3. Sensibilidades a spreads (só com os perfis, sem resimular) e bump
// =============================================================================
//  Todas devolvem, por faixa da curva, a variação de CADA medida: com survival_weighting, o
//  crédito de um lado mexe também nas medidas do outro (e no FVA e no ColVA).
namespace detail {
template <class Bump>
std::vector<XvaMeasures> profile_bumps(const GenericResult& r, const XvaCurves& c, std::size_t buckets, Bump&& bump) {
    const XvaMeasures base = integrate(r, c).total;
    std::vector<XvaMeasures> out;
    for (std::size_t b = 0; b < buckets; ++b) {
        XvaCurves k = c;
        bump(k, b);
        out.push_back(integrate(r, k).total - base);
    }
    return out;
}
}  // namespace detail

// +1 bp no spread de CDS da contraparte `set`, com os perfis parados (d lambda = 1 bp / LGD)
inline std::vector<XvaMeasures> cr01(const GenericResult& r, const XvaCurves& c, std::size_t set) {
    return detail::profile_bumps(r, c, c.hazard.at(set).values.size(), [&](XvaCurves& k, std::size_t b) {
        k.hazard[set].values[b] += 1e-4 / k.lgd[set];
    });
}
// +1 bp no nosso spread de CDS (a componente .dva é o DVA01). Não mexe nas curvas de funding.
inline std::vector<XvaMeasures> own_cr01(const GenericResult& r, const XvaCurves& c) {
    return detail::profile_bumps(r, c, c.own.hazard.values.size(),
                                 [](XvaCurves& k, std::size_t b) { k.own.hazard.values[b] += 1e-4 / k.own.lgd; });
}
// +1 bp nas curvas de captação e de aplicação (as duas precisam ter as mesmas faixas)
inline std::vector<XvaMeasures> ftp01(const GenericResult& r, const XvaCurves& c) {
    if (c.fund.borrow.edges != c.fund.lend.edges) throw std::invalid_argument("ftp01: borrow e lend com faixas diferentes");
    return detail::profile_bumps(r, c, c.fund.borrow.values.size(), [](XvaCurves& k, std::size_t b) {
        k.fund.borrow.values[b] += 1e-4;
        k.fund.lend.values[b] += 1e-4;
    });
}
// +1 bp nos spreads de remuneração do colateral recebido e do entregue
inline std::vector<XvaMeasures> col_spread01(const GenericResult& r, const XvaCurves& c) {
    if (c.col_rec.edges != c.col_post.edges)
        throw std::invalid_argument("col_spread01: spreads de colateral com faixas diferentes");
    return detail::profile_bumps(r, c, c.col_rec.values.size(), [](XvaCurves& k, std::size_t b) {
        k.col_rec.values[b] += 1e-4;
        k.col_post.values[b] += 1e-4;
    });
}

// Vega agregada por fator PCA: sum_d dXVA/ds[k][d] * s[k][d], a variação para +100% relativo na vol
// do fator (vezes 0,01: por +1%). Resultado [curva][k].
inline std::vector<std::vector<double>> factor_vega(const VolState& vega, const VolState& vol) {
    std::vector<std::vector<double>> out(vega.curve.size());
    for (std::size_t c = 0; c < vega.curve.size(); ++c)
        for (std::size_t k = 0; k < vega.curve[c].size(); ++k) {
            double s = 0.0;
            for (std::size_t d = 0; d < vega.curve[c][k].size(); ++d) s += vega.curve[c][k][d] * vol.curve[c][k][d];
            out[c].push_back(s);
        }
    return out;
}

struct BumpResult {
    double dcva = 0.0, ddva = 0.0, dfva = 0.0, dcolva = 0.0;
};
// Diferença central na direção `dir`, com as mesmas sementes: [XVA(s + e dir) - XVA(s - e dir)] / 2e
inline BumpResult bump(const GenericEngine& e, const State& dir, double eps) {
    const State s = e.state(), up = axpy(s, eps, dir), dn = axpy(s, -eps, dir);
    const GenericResult a = e.run(SensMode::None, &up), b = e.run(SensMode::None, &dn);
    const double k = 0.5 / eps;
    return {(a.cva - b.cva) * k, (a.dva - b.dva) * k, (a.fva - b.fva) * k, (a.colva - b.colva) * k};
}
// O mesmo, na direção `dir` das vols (absolutas). Recompila o motor dos dois lados.
inline BumpResult bump_vol(const GenericEngine& e, const VolState& dir, double eps) {
    const GenericResult a = e.with_vols(dir, eps).run(), b = e.with_vols(dir, -eps).run();
    const double k = 0.5 / eps;
    return {(a.cva - b.cva) * k, (a.dva - b.dva) * k, (a.fva - b.fva) * k, (a.colva - b.colva) * k};
}

// =============================================================================
//  4. Montagem de trades comuns
// =============================================================================
namespace detail {
inline std::vector<double> schedule(double T, double period) {  // de T para trás
    std::vector<double> d;
    for (double t = T; t > 1e-9; t -= period) d.push_back(t);
    std::reverse(d.begin(), d.end());
    return d;
}
}  // namespace detail

// Pré com cupons (taxa anual exponencial) contra CDI pago nas mesmas datas
inline GenericTrade fixed_vs_cdi(std::string id, const std::string& dom, double rate, double T, double notional,
                                 bool receive_fixed, double period = 0.5, double cdi_accrued = 1.0) {
    GenericTrade t;
    t.id = std::move(id);
    const double s = receive_fixed ? 1.0 : -1.0, cpn = std::pow(1.0 + rate, period) - 1.0;
    const auto dates = detail::schedule(T, period);
    for (double d : dates) t.flows.push_back({dom, d, s * notional * (cpn + (d == dates.back() ? 1.0 : 0.0)), "", {}, {}});
    t.cdi.push_back({-s * notional, dates, cdi_accrued});
    return t;
}

// Fluxos fixos em moeda estrangeira (principal em unidades da moeda) contra CDI sobre notional_dom
inline GenericTrade foreign_vs_cdi(std::string id, const std::string& dom, const std::string& fx, double rate, double T,
                                   double notional_for, double notional_dom, bool receive_foreign, double period = 0.5) {
    GenericTrade t;
    t.id = std::move(id);
    const double s = receive_foreign ? 1.0 : -1.0;
    const auto dates = detail::schedule(T, period);
    for (double d : dates)
        t.flows.push_back({dom, d, s * notional_for * (rate * period + (d == dates.back() ? 1.0 : 0.0)), fx, {}, {}});
    t.cdi.push_back({-s * notional_dom, dates, 1.0});
    return t;
}

// SOFR (tenor "1D") ou Term SOFR ("3M", "6M", ...) + spread, com principal em moeda estrangeira, contra CDI
// sobre notional_dom. A perna Term paga a cada tenor; a 1D, a cada `period`.
inline GenericTrade sofr_vs_cdi(std::string id, const std::string& curve, const std::string& fx, const std::string& tenor,
                                double spread, double T, double notional_for, double notional_dom, bool receive_sofr,
                                double period = 0.5, int fixing_lag = 2) {
    GenericTrade t;
    t.id = std::move(id);
    const double s = receive_sofr ? 1.0 : -1.0;
    const int m = tenor_months(tenor);
    GenericFloatLeg l;
    l.curve = curve, l.scalar = fx, l.tenor = tenor, l.spread = spread, l.fixing_lag = fixing_lag;
    l.notional = s * notional_for;
    l.pay_dates = detail::schedule(T, m ? m / 12.0 : period);
    t.cdi.push_back({-s * notional_dom, l.pay_dates, 1.0});
    t.floats.push_back(std::move(l));
    return t;
}

// Cap (paga se o CDI passar do strike) ou floor (se ficar abaixo) sobre o CDI acumulado de cada período. `period` = T: um
// pagamento só, no fim, como a opção de IDI. strike ao ano, exponencial. notional > 0: compramos
inline GenericTrade cdi_option(std::string id, const std::string& dom, RateOption kind, double strike, double T, double notional, double period) {
    GenericTrade t;
    t.id = std::move(id);
    GenericFloatLeg l;
    l.curve = dom, l.notional = notional, l.pay_dates = detail::schedule(T, period), l.principal = false;
    l.option = kind, l.strike = strike, l.compounded_strike = true;
    t.floats.push_back(std::move(l));
    return t;
}
// Cap ou floor sobre SOFR, em moeda estrangeira. Term ("3M", ...): o primeiro período fica de fora, como no mercado, porque
// a taxa dele é a de hoje. "1D": taxa acumulada no período, desde o primeiro
inline GenericTrade sofr_option(std::string id, const std::string& curve, const std::string& fx, const std::string& tenor, RateOption kind,
                                double strike, double T, double notional_for, double period = 0.25, int fixing_lag = 2) {
    GenericTrade t;
    t.id = std::move(id);
    const int m = tenor_months(tenor);
    GenericFloatLeg l;
    l.curve = curve, l.scalar = fx, l.tenor = tenor, l.fixing_lag = fixing_lag, l.notional = notional_for, l.principal = false;
    l.pay_dates = detail::schedule(T, m ? m / 12.0 : period);
    l.option = kind, l.strike = strike;
    if (m) {
        if (l.pay_dates.size() < 2) throw std::invalid_argument("Trade " + t.id + ": cap ou floor de Term SOFR pede prazo maior que o tenor");
        l.start = l.pay_dates.front(), l.pay_dates.erase(l.pay_dates.begin());
    }
    t.floats.push_back(std::move(l));
    return t;
}

// Perna de inflação com principal, acrescentada a `t`. Em cada período l, com saldo N_l, cupom i e
// tau = (datas): paga N ( R (1+i)^tau - 1 ) + amortização, com R = I(fim)/I(início) se `reset`
// (IPCA Reset: o principal não acumula inflação), ou tudo vezes I(fim)/index_base (IPCA normal).
//   index_dates[l]: data do índice no fim do período l (com a defasagem). index_base: o índice de
//   hoje para o primeiro período (reset) ou o da contratação (sem reset).
struct InflationLeg {
    std::string dom, index;
    double notional = 0.0;  // com sinal: + recebemos
    double coupon = 0.0, start = 0.0, index_base = 1.0;
    std::vector<double> pay_dates, index_dates, amort;  // amort > 0; vazio: tudo no fim
    bool reset = true;
};
inline void add_inflation_leg(GenericTrade& t, const InflationLeg& l) {
    if (l.index_dates.size() != l.pay_dates.size() || (!l.amort.empty() && l.amort.size() != l.pay_dates.size()))
        throw std::invalid_argument("Trade " + t.id + ": perna de inflacao com vetores de tamanhos diferentes");
    const double sign = l.notional < 0.0 ? -1.0 : 1.0;
    double N = std::fabs(l.notional), S = l.start;
    for (std::size_t j = 0; j < l.pay_dates.size(); ++j) {
        const double T = l.pay_dates[j], g = std::pow(1.0 + l.coupon, T - S);
        const double am = j + 1 == l.pay_dates.size() ? N : l.amort.empty() ? 0.0 : l.amort[j];
        GenericFlow f{l.dom, T, 0.0, l.index, l.index_dates[j], {}};
        if (l.reset) {
            f.amount = sign * N * g;
            if (j == 0) f.reset_fixing = l.index_base; else f.t_reset = l.index_dates[j - 1];
            t.flows.push_back(f);
            t.flows.push_back({l.dom, T, sign * (am - N), "", {}, {}});
        } else {
            f.amount = sign * (N * (g - 1.0) + am) / l.index_base;
            t.flows.push_back(f);
        }
        N -= am;
        S = T;
    }
}

// quantity * (S(T_fix) - K), pago em T_pay
inline GenericTrade forward_on(std::string id, const std::string& dom, const std::string& asset, double K, double T_fix,
                               double T_pay, double quantity) {
    GenericTrade t;
    t.id = std::move(id);
    t.flows.push_back({dom, T_pay, quantity, asset, T_fix, {}});
    t.flows.push_back({dom, T_pay, -quantity * K, "", {}, {}});
    return t;
}

inline GenericTrade option_on(std::string id, const std::string& dom, const std::string& asset, double K, double T,
                              double quantity, bool call) {
    GenericTrade t;
    t.id = std::move(id);
    t.flows.push_back({dom, T, quantity, asset, {}, {}, true, K, call});
    return t;
}

// Europeia com o fixing antes do pagamento, como no NDF: quantity * max( +-(S(T_fix) - K), 0 ) em T_pay
inline GenericTrade european_on(std::string id, const std::string& dom, const std::string& asset, double K, double T_fix, double T_pay, double quantity, bool call) {
    GenericTrade t = option_on(std::move(id), dom, asset, K, T_pay, quantity, call);
    t.flows[0].t_fix = T_fix;
    return t;
}
// Lookback. Sem K: strike flutuante. `extreme`: o máximo ou mínimo já observado, se o período começou antes de hoje
inline GenericTrade lookback_on(std::string id, const std::string& dom, const std::string& asset, std::optional<double> K, bool daily, double T_fix, double T_pay, double quantity, bool call, double extreme = 0.0) {
    GenericTrade t = european_on(std::move(id), dom, asset, K.value_or(0.0), T_fix, T_pay, quantity, call);
    t.flows[0].floating_strike = !K;
    t.flows[0].lookback = Lookback{daily, extreme};
    return t;
}
// Americana: exercício em qualquer dia até T_fix, pago com o mesmo atraso do vencimento (T_pay - T_fix)
inline GenericTrade american_on(std::string id, const std::string& dom, const std::string& asset, double K, double T_fix, double T_pay, double quantity, bool call) {
    GenericTrade t = european_on(std::move(id), dom, asset, K, T_fix, T_pay, quantity, call);
    t.flows[0].american = true;
    return t;
}
// Knock-in ou knock-out. O nível acima do câmbio de `spot` é barreira de alta; abaixo, de baixa
inline GenericTrade barrier_on(std::string id, const std::string& dom, const std::string& asset, double K, double level, double spot, bool in, bool daily, double T_fix, double T_pay, double quantity, bool call) {
    if (!(level > 0.0) || level == spot) throw std::invalid_argument(id + ": barreira > 0 e diferente do cambio de hoje");
    GenericTrade t = european_on(std::move(id), dom, asset, K, T_fix, T_pay, quantity, call);
    t.flows[0].barrier = Barrier{level, level > spot, in, daily, false};
    return t;
}
// quantity > 0: compra a call de K_call e vende a put de K_put, como um NDF comprado que não se mexe entre os dois strikes
inline GenericTrade collar_on(std::string id, const std::string& dom, const std::string& asset, double K_put, double K_call, double T_fix, double T_pay, double quantity) {
    GenericTrade t = european_on(std::move(id), dom, asset, K_call, T_fix, T_pay, quantity, true);
    t.flows.push_back(european_on("", dom, asset, K_put, T_fix, T_pay, -quantity, false).flows[0]);
    return t;
}
// Call spread: compra a call de K_low e vende a de K_high. Put spread: compra a put de K_high e vende a de K_low
inline GenericTrade spread_on(std::string id, const std::string& dom, const std::string& asset, double K_low, double K_high, double T_fix, double T_pay, double quantity, bool call) {
    GenericTrade t = european_on(std::move(id), dom, asset, call ? K_low : K_high, T_fix, T_pay, quantity, call);
    t.flows.push_back(european_on("", dom, asset, call ? K_high : K_low, T_fix, T_pay, -quantity, call).flows[0]);
    return t;
}
// Digital: `cash` se S(T_fix) passar de K (call) ou ficar abaixo (put). É um spread estreito, centrado em K e com largura
// `width` (fração de K): com smile, cada ponta usa a sua vol e o preço pega a inclinação, que N(d2) com uma vol só perde.
// O payoff fica contínuo, e a derivada existe também depois do fixing. Ver docs/conceitos/opcoes_de_cambio.md
inline GenericTrade digital_on(std::string id, const std::string& dom, const std::string& asset, double K, double T_fix, double T_pay, double cash, bool call, double width = 0.01) {
    if (!(width > 0.0 && width < 1.0)) throw std::invalid_argument("Trade " + id + ": largura da digital entre 0 e 1");
    return spread_on(std::move(id), dom, asset, K * (1.0 - 0.5 * width), K * (1.0 + 0.5 * width), T_fix, T_pay, cash / (K * width), call);
}

// Média simples dos `n` dias úteis que terminam em T_last. n = 1: só o último dia (o NDF comum)
inline std::vector<AverageFixing> daily_average(double T_last, int n) {
    const int last = static_cast<int>(std::lround(T_last * kDaysPerYear));
    if (n < 1 || n > last) throw std::invalid_argument("media: de 1 dia ate o prazo do fixing");
    std::vector<AverageFixing> a;
    for (int d = last - n + 1; d <= last; ++d) a.push_back({d / double(kDaysPerYear), 1.0 / n, {}});
    return a;
}
// NDF asiático: quantity * (A - K)
inline GenericTrade asian_forward_on(std::string id, const std::string& dom, const std::string& asset, double K,
                                     std::vector<AverageFixing> average, double T_pay, double quantity) {
    GenericTrade t;
    t.id = std::move(id);
    GenericFlow f{dom, T_pay, quantity, asset, {}, {}};
    f.average = std::move(average);
    t.flows = {std::move(f), {dom, T_pay, -quantity * K, "", {}, {}}};
    return t;
}
// Strike flutuante: quantity * (S(T_fix) - A)
inline GenericTrade asian_floating_forward_on(std::string id, const std::string& dom, const std::string& asset, double T_fix,
                                              std::vector<AverageFixing> average, double T_pay, double quantity) {
    GenericTrade t;
    t.id = std::move(id);
    GenericFlow f{dom, T_pay, -quantity, asset, {}, {}};
    f.average = std::move(average);
    t.flows = {{dom, T_pay, quantity, asset, T_fix, {}}, std::move(f)};
    return t;
}
// Opção sobre a média: quantity * max( +-(A - K), 0 )
inline GenericTrade asian_option_on(std::string id, const std::string& dom, const std::string& asset, double K,
                                    std::vector<AverageFixing> average, double T_pay, double quantity, bool call) {
    GenericTrade t;
    t.id = std::move(id);
    GenericFlow f{dom, T_pay, quantity, asset, {}, {}, true, K, call};
    f.average = std::move(average);
    t.flows = {std::move(f)};
    return t;
}
// Strike flutuante. call: quantity * max( S(T_fix) - A, 0 );  put: quantity * max( A - S(T_fix), 0 )
inline GenericTrade asian_floating_option_on(std::string id, const std::string& dom, const std::string& asset, double T_fix,
                                             std::vector<AverageFixing> average, double T_pay, double quantity, bool call) {
    GenericTrade t = asian_option_on(std::move(id), dom, asset, 0.0, std::move(average), T_pay, quantity, call);
    t.flows[0].t_fix = T_fix, t.flows[0].floating_strike = true;
    return t;
}

}  // namespace qf::xa::gmc
