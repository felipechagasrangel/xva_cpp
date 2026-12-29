#pragma once
// =============================================================================
//  Portfólio, netting set, CSA e trades
// =============================================================================
//
// NETTING SET: o conjunto de trades com UMA contraparte cobertos pelo mesmo
// acordo de compensação (ISDA / CGD no Brasil). No default, os valores dos
// trades se somam e só o líquido é devido:
//
//   perda no default = LGD * max( sum_k V_k - C , 0 )      (com netting)
//                    = LGD * sum_k max(V_k, 0)             (sem netting)
//
// CSA (Credit Support Annex): o anexo de garantias. Define quanto colateral
// cada lado entrega em função do MtM líquido V:
//
//   exigido(V) = max(V - TH_cpty, 0) - max(-V - TH_own, 0) + IA
//
//   TH_cpty  threshold da contraparte: ela só entrega o que passar disso
//   TH_own   nosso threshold
//   IA       independent amount (líquido): + nós recebemos, - nós entregamos
//   MTA      minimum transfer amount: chamadas menores que isso não acontecem
//   rounding arredondamento do valor transferido
//   MPOR     margin period of risk: tempo entre a última chamada de margem
//            honrada e o fechamento das posições após o default (10 dias úteis
//            é o padrão para bilaterais). O colateral em t reflete V(t - MPOR).
//
// Convenção de sinal em todo o código: C > 0 = colateral que NÓS recebemos.
//
// CSA DO NETTING SET x CSA DO TRADE
//   O caso comum é um CSA para o netting set inteiro. Mas um trade pode ter um
//   acordo de garantias próprio (ex.: um trade com margem específica, ou trades
//   novos num CSA novo enquanto os antigos ficam no legado). O netting no
//   default continua valendo para TODOS os trades do netting set (quem
//   compensa é o ISDA/CGD); o que muda é o cálculo do colateral. Cada CSA forma
//   um GRUPO DE COLATERAL (o "margin agreement" do SA-CCR) que olha só os seus
//   trades:
//
//     C_g(t) = regra do CSA g aplicada a V_g(t - MPOR_g),   V_g = sum_{k em g} V_k
//     E(t)   = sum_k V_k(t) - sum_g C_g(t)
//
//   Trades sem CSA próprio caem no CSA do netting set (se houver) ou ficam sem
//   colateral. Trades cujo CSA tem o mesmo `id` dividem o grupo (os termos
//   precisam ser idênticos); um CSA de trade sem `id` é um grupo só daquele trade.
//
// PORTFÓLIO: os netting sets do livro (várias contrapartes). CVA e DVA somam
// por netting set (cada um depende de um default). O funding NÃO soma: a
// tesouraria capta o líquido do livro inteiro. Ver xva.hpp.

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "qf/xasset/brl_swaps.hpp"

namespace qf::xa {

// CSA UNILATERAL: o lado que nao entrega tem threshold que nunca se alcanca
inline constexpr double kNeverPosts = 1e18;

struct Csa {
    std::string currency = "BRL";    // colateral em BRL remunerado a CDI (não há custo de carregamento)
    double threshold_cpty = 0.0;     // BRL
    double threshold_own = 0.0;      // BRL
    double mta_cpty = 0.0;           // MTA quando a contraparte entrega
    double mta_own = 0.0;            // MTA quando nós entregamos
    double independent_amount = 0.0; // + recebemos, - entregamos
    double rounding = 0.0;           // arredonda cada transferência (0 = sem arredondamento)
    int mpor_days = 10;              // dias úteis
    int margin_frequency_days = 1;   // dias úteis entre chamadas: 1 diária, 5 semanal, 10 quinzenal, 21 mensal. Escolhe a grade (GridKind::FromCsa)
    bool rehypothecation = true;     // colateral recebido pode ser reusado (financia a posição)
    std::string id;                  // identifica o acordo: trades com o mesmo id dividem o grupo de colateral

    bool client_posts() const { return threshold_cpty < kNeverPosts; }
    bool we_post() const { return threshold_own < kNeverPosts; }
    double mpor() const { return mpor_days / 252.0; }

    double required(double v) const {
        return std::max(v - threshold_cpty, 0.0) - std::max(-v - threshold_own, 0.0) + independent_amount;
    }

    // Nova posição de colateral, partindo de `held`, numa chamada de margem com MtM v.
    double call(double held, double v) const {
        double delta = required(v) - held;
        if (delta > 0.0 && delta < mta_cpty) return held;   // contraparte entregaria pouco
        if (delta < 0.0 && -delta < mta_own) return held;   // nós entregaríamos (ou devolveríamos) pouco
        if (rounding > 0.0) delta = std::round(delta / rounding) * rounding;
        return held + delta;
    }

    // Mesmos termos econômicos (ignora o id).
    bool same_terms(const Csa& o) const {
        return currency == o.currency && threshold_cpty == o.threshold_cpty && threshold_own == o.threshold_own &&
               mta_cpty == o.mta_cpty && mta_own == o.mta_own && independent_amount == o.independent_amount &&
               rounding == o.rounding && mpor_days == o.mpor_days &&
               margin_frequency_days == o.margin_frequency_days && rehypothecation == o.rehypothecation;
    }

    void validate() const {
        if (threshold_cpty < 0 || threshold_own < 0 || mta_cpty < 0 || mta_own < 0 || rounding < 0 || mpor_days < 0)
            throw std::invalid_argument("Csa: thresholds, MTAs, rounding e MPOR precisam ser >= 0");
        if (currency != "BRL")
            throw std::invalid_argument("Csa: so colateral em BRL e suportado (o cubo nao tem a curva do colateral)");
    }
};

// -----------------------------------------------------------------------------
//  Trade: dados do contrato + o instrumento
// -----------------------------------------------------------------------------
using Instrument = std::variant<SwapDiPre, SwapDiIpca, SwapDiUsd>;

struct Trade {
    std::string id;
    std::string trade_date;  // ISO, informativo
    std::string book;        // informativo
    Instrument instrument;
    std::optional<Csa> csa;  // CSA próprio do trade (sem valor: usa o do netting set, se houver)

    std::string type() const {
        switch (instrument.index()) {
            case 0: return "DI x Pre";
            case 1: return "DI x IPCA";
            default: return "DI x USD";
        }
    }
    double notional() const {
        return std::visit([](const auto& s) { return s.notional; }, instrument);
    }
    double start() const {
        return std::visit([](const auto& s) { return s.start; }, instrument);
    }
    double maturity() const {
        return std::visit([](const auto& s) { return s.maturity; }, instrument);
    }
    std::vector<double> dates() const {
        return std::visit([](const auto& s) { return s.dates(); }, instrument);
    }
    // "recebe Pre", "paga USD", ...
    std::string direction() const {
        struct V {
            std::string operator()(const SwapDiPre& s) const { return s.receive_fixed ? "recebe Pre" : "paga Pre"; }
            std::string operator()(const SwapDiIpca& s) const { return s.receive_ipca ? "recebe IPCA" : "paga IPCA"; }
            std::string operator()(const SwapDiUsd& s) const { return s.receive_usd ? "recebe USD" : "paga USD"; }
        };
        return std::visit(V{}, instrument);
    }
    double fixed_rate() const {
        struct V {
            double operator()(const SwapDiPre& s) const { return s.fixed_rate; }
            double operator()(const SwapDiIpca& s) const { return s.coupon; }
            double operator()(const SwapDiUsd& s) const { return s.coupon; }
        };
        return std::visit(V{}, instrument);
    }

    template <class Pricer>
    double mtm(const ScenarioCube<double>& c, std::size_t sim, std::size_t step, const Pricer& p) const {
        return std::visit([&](const auto& s) { return s.mtm(c, sim, step, p); }, instrument);
    }
    double pv_analytic(const Market& m) const {
        return std::visit([&](const auto& s) { return qf::xa::pv_analytic(s, m); }, instrument);
    }
};

// -----------------------------------------------------------------------------
//  Grupo de colateral: um CSA e os trades (índices no netting set) que ele cobre
// -----------------------------------------------------------------------------
struct CollateralGroup {
    std::string key;                 // id do CSA, "ns:<netting set>" ou "trade:<trade>"
    Csa csa;
    std::vector<std::size_t> trades;
    std::optional<double> balance;   // colateral em carteira hoje (sem valor: o exigido em V_g(0))
};

// -----------------------------------------------------------------------------
//  NettingSet
// -----------------------------------------------------------------------------
class NettingSet {
public:
    NettingSet(std::string id, std::string counterparty, std::string credit_curve)
        : id_(std::move(id)), counterparty_(std::move(counterparty)), credit_curve_(std::move(credit_curve)) {}

    // ---- dados ---------------------------------------------------------------
    const std::string& id() const { return id_; }
    const std::string& counterparty() const { return counterparty_; }
    const std::string& credit_curve() const { return credit_curve_; }  // nome da curva de crédito da contraparte
    const std::vector<Trade>& trades() const { return trades_; }
    const std::optional<Csa>& csa() const { return csa_; }             // CSA do netting set inteiro
    bool netting_enforceable() const { return netting_; }
    // Colateral em carteira hoje no CSA do netting set (+ recebido). Sem valor: o exigido em V(0).
    const std::optional<double>& collateral_balance() const { return balance_; }

    // ---- montagem ------------------------------------------------------------
    NettingSet& add_trade(Trade t) {
        for (const auto& x : trades_)
            if (x.id == t.id) throw std::invalid_argument("NettingSet " + id_ + ": trade repetido " + t.id);
        if (t.maturity() <= 0.0) throw std::invalid_argument("NettingSet " + id_ + ": trade vencido " + t.id);
        if (t.csa) t.csa->validate();
        trades_.push_back(std::move(t));
        return *this;
    }
    NettingSet& set_csa(Csa c) {
        c.validate();
        csa_ = std::move(c);
        return *this;
    }
    NettingSet& clear_csa() {
        csa_.reset();
        return *this;
    }
    NettingSet& set_netting_enforceable(bool b) {
        netting_ = b;
        return *this;
    }
    // Colateral em carteira hoje no CSA do netting set.
    NettingSet& set_collateral_balance(double c) {
        balance_ = c;
        return *this;
    }
    // Colateral em carteira hoje num grupo específico (a `key` de collateral_groups()).
    NettingSet& set_collateral_balance(const std::string& group_key, double c) {
        group_balances_[group_key] = c;
        return *this;
    }

    // Os grupos de colateral. Vazio se o netting não é executável: sem netting
    // o colateral também não é reconhecido (ver docs/conceitos/credito_csa_xva.md).
    std::vector<CollateralGroup> collateral_groups() const {
        std::vector<CollateralGroup> g;
        if (!netting_) return g;
        const std::string main_key = csa_ ? (csa_->id.empty() ? "ns:" + id_ : csa_->id) : std::string();
        for (std::size_t k = 0; k < trades_.size(); ++k) {
            const Trade& t = trades_[k];
            const Csa* c = t.csa ? &*t.csa : (csa_ ? &*csa_ : nullptr);
            if (!c) continue;  // trade sem colateral
            const std::string key = t.csa ? (c->id.empty() ? "trade:" + t.id : c->id) : main_key;
            auto it = std::find_if(g.begin(), g.end(), [&](const CollateralGroup& x) { return x.key == key; });
            if (it == g.end()) {
                CollateralGroup ng{key, *c, {}, std::nullopt};
                if (auto b = group_balances_.find(key); b != group_balances_.end())
                    ng.balance = b->second;
                else if (key == main_key)
                    ng.balance = balance_;
                g.push_back(ng);
                it = g.end() - 1;
            } else if (!it->csa.same_terms(*c)) {
                throw std::invalid_argument("NettingSet " + id_ + ": CSA '" + key +
                                            "' com termos diferentes no trade " + t.id);
            }
            it->trades.push_back(k);
        }
        return g;
    }

    // ---- derivados -----------------------------------------------------------
    double maturity() const {
        double m = 0.0;
        for (const auto& t : trades_) m = std::max(m, t.maturity());
        return m;
    }
    std::vector<double> dates() const {
        std::vector<double> d;
        for (const auto& t : trades_)
            for (double x : t.dates()) d.push_back(x);
        return d;
    }
    double gross_notional() const {
        double n = 0.0;
        for (const auto& t : trades_) n += t.notional();
        return n;
    }
    double pv_analytic(const Market& m) const {
        double v = 0.0;
        for (const auto& t : trades_) v += t.pv_analytic(m);
        return v;
    }

    void validate() const {
        if (trades_.empty()) throw std::invalid_argument("NettingSet " + id_ + ": sem trades");
        const auto groups = collateral_groups();  // também confere CSAs de mesmo id com termos diferentes
        if (!netting_) return;
        for (const auto& kv : group_balances_) {
            bool found = false;
            for (const auto& gr : groups) found = found || gr.key == kv.first;
            if (!found)
                throw std::invalid_argument("NettingSet " + id_ + ": saldo de colateral para grupo inexistente " +
                                            kv.first);
        }
    }

private:
    std::string id_, counterparty_, credit_curve_;
    std::vector<Trade> trades_;
    std::optional<Csa> csa_;
    bool netting_ = true;
    std::optional<double> balance_;
    std::map<std::string, double> group_balances_;
};

// -----------------------------------------------------------------------------
//  Portfolio: os netting sets do livro
// -----------------------------------------------------------------------------
class Portfolio {
public:
    explicit Portfolio(std::string name = "portfolio") : name_(std::move(name)) {}

    const std::string& name() const { return name_; }
    const std::vector<NettingSet>& netting_sets() const { return sets_; }
    std::size_t size() const { return sets_.size(); }

    // Ids de netting set e de trade são únicos no portfólio inteiro.
    Portfolio& add(NettingSet ns) {
        ns.validate();
        for (const auto& x : sets_) {
            if (x.id() == ns.id()) throw std::invalid_argument("Portfolio: netting set repetido " + ns.id());
            for (const auto& a : x.trades())
                for (const auto& b : ns.trades())
                    if (a.id == b.id)
                        throw std::invalid_argument("Portfolio: trade " + a.id + " em " + x.id() + " e " + ns.id());
        }
        sets_.push_back(std::move(ns));
        return *this;
    }

    const NettingSet& at(const std::string& id) const {
        for (const auto& x : sets_)
            if (x.id() == id) return x;
        throw std::out_of_range("Portfolio: netting set inexistente " + id);
    }

    double maturity() const {
        double m = 0.0;
        for (const auto& x : sets_) m = std::max(m, x.maturity());
        return m;
    }
    std::vector<double> dates() const {
        std::vector<double> d;
        for (const auto& x : sets_)
            for (double t : x.dates()) d.push_back(t);
        return d;
    }
    std::size_t n_trades() const {
        std::size_t n = 0;
        for (const auto& x : sets_) n += x.trades().size();
        return n;
    }
    double gross_notional() const {
        double n = 0.0;
        for (const auto& x : sets_) n += x.gross_notional();
        return n;
    }
    double pv_analytic(const Market& m) const {
        double v = 0.0;
        for (const auto& x : sets_) v += x.pv_analytic(m);
        return v;
    }
    // Curvas de crédito que o cálculo vai pedir (uma por nome distinto).
    std::vector<std::string> credit_curves() const {
        std::vector<std::string> c;
        for (const auto& x : sets_)
            if (std::find(c.begin(), c.end(), x.credit_curve()) == c.end()) c.push_back(x.credit_curve());
        return c;
    }

    void validate() const {
        if (sets_.empty()) throw std::invalid_argument("Portfolio " + name_ + ": vazio");
        for (const auto& x : sets_) x.validate();
    }

private:
    std::string name_;
    std::vector<NettingSet> sets_;
};

}  // namespace qf::xa
