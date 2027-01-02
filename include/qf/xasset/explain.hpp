#pragma once
// =============================================================================
//  Explain diário: por que o XVA mudou de D-1 para D
// =============================================================================
//
//  Cada netting set é reprecificado em degraus. Um degrau troca UM grupo de dados de ontem pelo de
//  hoje, e a diferença entre dois degraus é o efeito daquele grupo:
//
//     XVA oficial de D-1
//       Time      passa os dias: a curva rola sobre os próprios forwards, spots e vols parados
//       Delta     curva a curva e ativo a ativo, para os níveis de hoje. O fixing do dia anda com o seu ativo
//       Fixing    o fixing oficial (PTAX, preço da bolsa) no lugar do spot do fechamento. Só existe com fixings.hpp
//       Vol       vols e correlações de hoje
//       Pd        curva de crédito de hoje para o rating de ONTEM (e a LGD)
//       Rating    troca para o rating de hoje
//       Own       o nosso crédito
//       Funding   captação, aplicação e remuneração do colateral
//       Exits     trades que saíram antes do vencimento
//       Entries   trades novos
//       Margin    o perfil de margem inicial de hoje no lugar do de ontem
//       Other     o que sobrou: CSA, aditivos, fixings diferentes do previsto. Sem mudança, é zero
//     XVA oficial de D
//
//  A soma fecha por construção: Other é a diferença até o número oficial. Por isso ele é também o
//  alarme: diferente de zero num dia sem evento quer dizer dado inconsistente.
//
//  A POSIÇÃO VEM POR ÚLTIMO. O hedge de ontem foi montado sobre a carteira de ontem. O efeito de
//  mercado precisa ser medido nessa mesma carteira para ser comparável com o previsto.
//
//  SLIPPAGE = efeito realizado - previsto, com previsto = soma( sensibilidade de D-1 x variação ).
//  convexity = 1/2 soma( (sensibilidade no fim - a de D-1) x variação ): a correção de segunda ordem.
//  O que nem ela explica são saltos (MTA) e ordens superiores. Os fatores andam em sequência, então os
//  termos cruzados caem no fator que anda depois: leia convexity e o resto no TOTAL, não por fator.
//
//  CUSTO da escada por netting set, além das duas rodadas oficiais: 1 (Time) + 1 por fator com variação + 1 com
//  deltas e vegas (Vol) + 0 a 2 (posição). Crédito e funding só reintegram os perfis: custo zero.
//
//  OS MESMOS DOIS DIAS EM ARQUIVOS (DayFiles). A escada acima acumula as trocas. A outra leitura, comum
//  nas mesas, troca um grupo por vez, sempre a partir de uma rodada cheia:
//     standard   nada trocado (em D-1 e em D: as duas rodadas oficiais)
//     theta      a carteira de D-1 na data de D, sem nenhuma novidade: a curva rola sobre os próprios forwards (o degrau Time)
//     market     o theta, com o mercado, o funding e os fixings de D
//     pd         o theta, com as curvas de default e os ratings de D
//     pos        tudo de D, com a posição de D-1
//  theta é o ponto de partida de market, pd e hedges: trocar a referência em um só contaria a rolagem duas vezes. O que não
//  cabe em nenhum deles é o cross: mercado e crédito mudando juntos. Ver docs/conceitos/theta_no_explain.md
//  Custa zero simulação: theta e market já são degraus da escada, e o pd só reintegra os perfis (menos com extinguisher).
//
//  COMMODITY EM DÓLAR. O motor simula C = c X e a "taxa" y da curva futura (commodity.hpp). O trader não vê nem C nem y:
//  vê o dólar, o preço em US$ e a curva futura. Por isso sensibilidades, variações e degraus são nestas coordenadas:
//     dólar X         sobe X com c parado: C sobe junto                         dV/dX|c = dV/dX + c dV/dC
//     preço c         sobe c com X parado: só C sobe
//     juro em dólar   sobe f_USD com os futuros parados: y sobe junto           (y = f_USD - g)
//     curva futura    g = d ln F_c / dT, a inclinação: só y se move, com sinal trocado
//  A vol fica nas coordenadas do motor: a do preço em reais, que mistura vol de c, vol de X e a correlação.
//
//  O motor roda por netting set, com FundingScope::NettingSet, para tudo somar. Com stable_draws a
//  soma é igual à carteira inteira cenário a cenário.

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "qf/xasset/fixings.hpp"
#include "qf/xasset/generic_mc.hpp"

namespace qf::xa::gmc {

// ---- entradas de um dia ---------------------------------------------------------
struct RatedSet {
    std::string rating;
    GenericNettingSet set;  // set.hazard é ignorado: vale a curva do rating
};
struct Book {
    std::string id;
    std::vector<RatedSet> sets;
};
// O MUNDO REAL DO PFE. CVA, DVA e FVA são preços: vol implícita, neutra ao risco. PFE é medida de risco: os cenários andam
// com a vol HISTÓRICA. As curvas e os spots de hoje são os mesmos, por isso aqui só há vols, correlações e o drift.
struct RealWorld {
    std::map<std::string, std::vector<std::vector<double>>> curve_vol;  // por curva-base
    std::map<std::string, std::pair<double, StepCurve>> spot_vol;       // nível e formato
    CorrelationData corr;
    std::string vol_source;
    bool zero_fx_drift = false;  // câmbio parado em média, em vez do diferencial de juros. O termo usado no MtM não muda
};
// `hist`: mercado do mesmo dia com as vols do PFE. Curvas ou spots diferentes dos de `va` são erro.
inline RealWorld real_world(const GenericMarket& va, const GenericMarket& hist) {
    auto near = [](double a, double b) { return std::fabs(a - b) <= 1e-9 * std::max(1.0, std::fabs(a)); };
    RealWorld w;
    for (const auto& c : va.curves) {
        const auto& h = hist.curves[hist.curve(c.name)];
        const auto &a = c.derived() ? c.spread : c.f0, &b = h.derived() ? h.spread : h.f0;
        if (c.derived() != h.derived()) throw std::invalid_argument("PFE: a curva " + c.name + " tem vol propria em um mercado e no outro nao");
        if (c.base_curve != h.base_curve || c.discounted_by != h.discounted_by || !std::equal(a.begin(), a.end(), b.begin(), b.end(), near))
            throw std::invalid_argument("PFE: a curva " + c.name + " difere entre os dois mercados. So as vols podem mudar");
        if (!c.derived()) w.curve_vol[c.name] = h.vol;
    }
    for (const auto& x : va.scalars) {
        const auto& h = hist.scalars[hist.scalar(x.name)];
        if (!near(x.S0, h.S0)) throw std::invalid_argument("PFE: o preco de " + x.name + " difere entre os dois mercados. So as vols podem mudar");
        w.spot_vol[x.name] = {h.vol, h.vol_shape};
    }
    w.corr = hist.corr, w.vol_source = hist.vol_source;
    return w;
}
// Mercado que simula com `w` e apreça com `va`
inline GenericMarket simulation_market(const GenericMarket& va, const RealWorld& w) {
    GenericMarket m = va;
    for (auto& c : m.curves) {
        if (c.derived()) continue;
        const auto it = w.curve_vol.find(c.name);
        if (it == w.curve_vol.end()) throw std::invalid_argument("PFE: sem vol historica para a curva " + c.name);
        c.vol = it->second;
    }
    for (auto& x : m.scalars) {
        const auto it = w.spot_vol.find(x.name);
        if (it == w.spot_vol.end()) throw std::invalid_argument("PFE: sem vol historica para " + x.name);
        x.vol = it->second.first, x.vol_shape = it->second.second;
        x.zero_drift = w.zero_fx_drift && x.drift.rate_differential && x.name != "IPCA";
    }
    m.corr = w.corr, m.vol_source = w.vol_source;
    m.pricing = std::make_shared<const GenericMarket>(va);
    return m;
}

struct Snapshot {
    std::string date;
    int day = 0;  // dias úteis desde uma origem qualquer
    GenericMarket market;         // o dos VAs
    std::optional<RealWorld> pfe;  // vazio: o PFE sai da mesma simulação dos VAs
    std::map<std::string, StepCurve> hazard;  // por rating
    OwnCredit own;
    FundingCurves fund;
    StepCurve col_rec = flat_curve(0.0), col_post = flat_curve(0.0);
    std::vector<Book> books;
    OfficialFixings fixings;  // os publicados até hoje. Vazio: o fixing de um dia é o spot do fechamento
    std::map<std::string, SupervisoryClass> asset_classes;  // para o capital: a classe dos ativos que não são câmbio nem commodity
    std::map<std::string, double> pfe_limit;  // limite de PFE por netting set (cadastro de crédito)
};

using Vas = std::array<double, 5>;  // CVA, DVA, FVA, ColVA, MVA
inline constexpr std::array<const char*, 5> kVaNames{"cva", "dva", "fva", "colva", "mva"};
inline Vas vas(const XvaMeasures& m) { return {m.cva, m.dva, m.fva(), m.colva, m.mva}; }
inline Vas vas(const GenericResult& r) { return {r.cva, r.dva, r.fva, r.colva, r.mva}; }
inline Vas operator-(const Vas& a, const Vas& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2], a[3] - b[3], a[4] - b[4]}; }
inline void add(Vas& a, const Vas& b, double k = 1.0) {
    for (std::size_t m = 0; m < a.size(); ++m) a[m] += k * b[m];
}
inline double total(const Vas& v) { return v[0] - v[1] + v[2] + v[3] + v[4]; }  // a deduzir de V(0)

// ---- passagem do tempo ------------------------------------------------------------
// A curva daqui a n dias se os forwards se realizarem: o balde j passa a cobrir n dias do vizinho.
// Preserva exatamente todos os fatores de desconto, menos no último balde (extrapolado).
inline std::vector<double> roll_curve(const std::vector<double>& f, int days) {
    std::vector<double> out(f.size());
    const std::size_t whole = static_cast<std::size_t>(days / kDaysPerBucket);
    const double w = (days % kDaysPerBucket) / double(kDaysPerBucket);
    auto at = [&](std::size_t j) { return f[std::min(j, f.size() - 1)]; };
    for (std::size_t j = 0; j < f.size(); ++j) out[j] = (1.0 - w) * at(j + whole) + w * at(j + whole + 1);
    return out;
}
inline GenericMarket roll_market(GenericMarket m, int days) {
    for (auto& c : m.curves) {
        auto& v = c.derived() ? c.spread : c.f0;
        v = roll_curve(v, days);
    }
    return m;
}

// ---- commodity em dólar: do que o motor simula para o que o trader vê ---------------
struct DollarCommodity {
    std::string code;              // "BRENT"
    std::size_t C = 0, X = 0, y = 0;  // preço em reais, dólar e "taxa" da curva futura
    std::vector<std::size_t> usd;  // curva do dólar e, se ela for derivada, a base
    std::string curve_name() const { return code + " curva"; }
    bool on_curve(std::size_t c) const { return std::find(usd.begin(), usd.end(), c) != usd.end(); }
    double rate(const GenericMarket& m, std::size_t j) const {  // forward em dólar no balde j
        double f = 0.0;
        for (std::size_t c : usd) f += m.curves[c].derived() ? m.curves[c].spread[j] : m.curves[c].f0[j];
        return f;
    }
};
inline std::vector<DollarCommodity> dollar_commodities(const GenericMarket& m) {
    std::vector<DollarCommodity> out;
    for (const auto& [pair, info] : m.commodities) {
        DollarCommodity d;
        d.C = m.scalar(pair), d.X = m.scalar(m.scalars[d.C].jumps_with), d.y = m.curve(m.scalars[d.C].drift.foreign);
        d.code = m.curves[d.y].name;
        const std::size_t f = m.curve(m.scalars[d.X].drift.foreign);
        d.usd = {f};
        if (m.curves[f].derived()) d.usd.push_back(m.base_of(f));
        out.push_back(std::move(d));
    }
    return out;
}
// Níveis de mercado como eles são cotados: kind e factor casam com SensRow e MoveRow
struct QuotedFactor {
    std::string kind, factor;
    std::vector<double> level;
};
inline QuotedFactor quoted_curve(const GenericMarket& m, const std::vector<DollarCommodity>& cmd, std::size_t c) {
    const auto& q = m.curves[c];
    for (const auto& d : cmd)
        if (d.y == c) {
            QuotedFactor o{"future", d.curve_name(), {}};
            for (std::size_t j = 0; j < q.f0.size(); ++j) o.level.push_back(d.rate(m, j) - q.f0[j]);
            return o;
        }
    return {q.credit_of.empty() ? "curve" : "hazard", q.name, q.derived() ? q.spread : q.f0};
}
inline QuotedFactor quoted_spot(const GenericMarket& m, const std::vector<DollarCommodity>& cmd, std::size_t x) {
    for (const auto& d : cmd)
        if (d.C == x) return {"spot", d.code, {m.scalars[x].S0 / m.scalars[d.X].S0}};
    return {"spot", m.scalars[x].name, {m.scalars[x].S0}};
}

// O trade `days` dias depois. Fixings do intervalo usam os spots de `fix`, e o CDI acumula a taxa de um
// dia de `carry` (o mercado de ontem). Sem valor: o trade venceu.
// `official` e `today` (Snapshot::day depois de passados os dias): o número publicado na data de cada fixing. Na
// commodity em reais entram os dois, preço em US$ e PTAX. Ver fixings.hpp
inline std::optional<GenericTrade> age(GenericTrade t, int days, const GenericMarket& fix, const GenericMarket& carry, const OfficialFixings* official = nullptr, int today = 0) {
    // valor de `asset` no fixing de `at` anos (<= 0, contados de hoje). `per`: a razão entre os dois
    auto value = [&](const std::string& asset, const std::string& per, double at) {
        const auto& s = fix.scalars[fix.scalar(asset)];
        const double S = per.empty() ? s.S0 : s.S0 / fix.scalars[fix.scalar(per)].S0;
        if (!official || official->empty()) return S;
        const int day = today + static_cast<int>(std::lround(at * kDaysPerYear));
        auto level = [&](const ScalarRiskFactors& x) { return official->need(x.name, day).value_or(x.S0); };
        if (!fix.commodities.count(asset)) return per.empty() ? level(s) : level(s) / level(fix.scalars[fix.scalar(per)]);
        const auto& X = fix.scalars[fix.scalar(s.jumps_with)];
        const double usd = official->need(s.drift.foreign, day).value_or(s.S0 / X.S0);
        return per == X.name ? usd : per.empty() ? usd * level(X) : usd * level(X) / level(fix.scalars[fix.scalar(per)]);
    };
    const double dt = days / double(kDaysPerYear);
    const double r = carry.curves[carry.curve(carry.numeraire)].f0.front();
    auto snap = [](double x) { return std::round(x * kDaysPerYear) / kDaysPerYear; };  // evita acumular arredondamento
    std::vector<GenericFlow> live;
    for (GenericFlow f : t.flows) {
        const double was_fix = f.t_fix.value_or(f.t_pay);
        const bool lag = f.t_fix.has_value();
        f.t_pay = snap(f.t_pay - dt);
        if (f.t_pay <= 0.0) continue;
        if (lag) f.t_fix = snap(was_fix - dt);
        if (!f.credit.empty()) f.t_alive = std::max(snap(f.t_alive - dt), 0.0);
        if (const double at = snap((f.average.empty() ? was_fix : f.average.back().t) - dt); !f.per.empty() && f.ratio_fx != RatioFx::Daily && !f.per_fixing && at <= 0.0) f.per_fixing = value(f.per, "", at);
        if (!f.scalar.empty() && lag && *f.t_fix <= 0.0 && !f.fixing) f.fixing = value(f.scalar, f.per, *f.t_fix);
        if (f.t_reset) {
            f.t_reset = snap(*f.t_reset - dt);
            if (*f.t_reset <= 0.0 && !f.reset_fixing) f.reset_fixing = value(f.scalar, f.per, *f.t_reset);
        }
        if (f.barrier && !f.barrier->touched && snap(was_fix) > 0.0) {  // mais de um dia de uma vez: só olha o último
            const double at = snap(was_fix - dt), S = at <= 0.0 && f.fixing ? *f.fixing : value(f.scalar, "", std::min(at, 0.0));
            f.barrier->touched = f.barrier->up ? S >= f.barrier->level : S <= f.barrier->level;
        }
        if (f.lookback && snap(was_fix) > 0.0) {  // o fechamento de ontem e o de hoje. O extremo durante o dia vem do sistema de posições
            const double at = snap(was_fix - dt), S = at <= 0.0 && f.fixing ? *f.fixing : value(f.scalar, "", std::min(at, 0.0)), s = f.call != f.floating_strike ? 1.0 : -1.0;
            const double old = carry.scalars[carry.scalar(f.scalar)].S0;  // vale se o período começou ontem
            double& e = f.lookback->extreme;
            e = s * std::max(s * (e > 0.0 ? e : old), s * S);
        }
        for (auto& q : f.average) {  // mais de um dia de uma vez, sem os oficiais: todos os fixings do intervalo no spot de `fix`
            q.t = snap(q.t - dt);
            if (q.t <= 0.0 && !q.value) {
                q.value = value(f.scalar, f.per, q.t);
                if (!f.per.empty() && f.ratio_fx == RatioFx::Daily) q.per_value = value(f.per, "", q.t);
            }
        }
        live.push_back(std::move(f));
    }
    t.flows = std::move(live);
    std::vector<GenericCdiLeg> legs;
    for (GenericCdiLeg l : t.cdi) {
        auto begin_of_period = [&] {  // início do período corrente
            double s = l.start;
            for (double d : l.pay_dates)
                if (d <= 0.0) s = std::max(s, d);
            return s;
        };
        const double before = begin_of_period();
        l.start = snap(l.start - dt);
        for (double& d : l.pay_dates) d = snap(d - dt);
        if (l.pay_dates.back() <= 0.0) continue;
        const double now = begin_of_period();
        const bool same = before <= 0.0 && std::fabs(now - (before - dt)) < 1e-9;
        if (now <= 0.0) l.accrued = (same ? l.accrued : 1.0) * std::exp(l.leverage * r * (same ? dt : -now));
        legs.push_back(std::move(l));
    }
    t.cdi = std::move(legs);
    std::vector<GenericFloatLeg> floats;
    for (GenericFloatLeg l : t.floats) {
        const int months = tenor_months(l.tenor);
        // forward acumulada da curva entre dois dias contados de hoje
        auto integral = [&](const GenericMarket& m, int a, int b) {
            const auto& c = m.curves[m.curve(l.curve)];
            const auto& base = m.curves[m.base_of(m.curve(l.curve))].f0;
            double s = 0.0;
            for (int d = std::max(a, 0); d < b; ++d) {
                const std::size_t j = std::min<std::size_t>(static_cast<std::size_t>(d / kDaysPerBucket), base.size() - 1);
                s += (base[j] + (c.derived() ? c.spread[j] : 0.0)) / kDaysPerYear;
            }
            return s;
        };
        auto day = [](double x) { return static_cast<int>(std::lround(x * kDaysPerYear)); };
        l.fixings.resize(l.pay_dates.size());
        double S = l.start;
        for (std::size_t j = 0; j < l.pay_dates.size(); ++j) {
            const int s = day(S), e = day(l.pay_dates[j]);
            if (months && !l.fixings[j] && s - l.fixing_lag - days <= 0) {
                // já tinha fixado ontem (trade novo, na curva de ontem) ou fixou no intervalo
                const bool before = s - l.fixing_lag <= 0;
                const double g = before ? integral(carry, s, e) : integral(fix, s - days, e - days);
                l.fixings[j] = std::expm1(g) / l.period_alpha(j, s / double(kDaysPerYear), e / double(kDaysPerYear));
            } else if (!months && s < days && e > days) {
                l.accrued = (s <= 0 ? l.accrued : 1.0) * std::exp(integral(carry, s, days));
            }
            S = l.pay_dates[j];
        }
        l.start = snap(l.start - dt);
        for (double& d : l.pay_dates) d = snap(d - dt);
        if (l.pay_dates.back() <= 0.0) continue;
        if (!months && std::any_of(l.pay_dates.begin(), l.pay_dates.end(), [](double d) { return d == 0.0; })) l.accrued = 1.0;
        floats.push_back(std::move(l));
    }
    t.floats = std::move(floats);
    if (t.flows.empty() && t.cdi.empty() && t.floats.empty()) return std::nullopt;
    return t;
}

// Os mesmos trades, na mesma data, com os mesmos fixings já conhecidos?
inline bool same_fixings(const GenericNettingSet& a, const GenericNettingSet& b) {
    if (a.trades.size() != b.trades.size()) return false;
    for (std::size_t k = 0; k < a.trades.size(); ++k) {
        const GenericTrade &p = a.trades[k], &q = b.trades[k];
        if (p.flows.size() != q.flows.size() || p.floats.size() != q.floats.size()) return false;
        for (std::size_t i = 0; i < p.flows.size(); ++i) {
            const GenericFlow &f = p.flows[i], &g = q.flows[i];
            if (f.fixing != g.fixing || f.per_fixing != g.per_fixing || f.reset_fixing != g.reset_fixing || f.average.size() != g.average.size()) return false;
            if (f.barrier && g.barrier && f.barrier->touched != g.barrier->touched) return false;
            if (f.lookback && g.lookback && f.lookback->extreme != g.lookback->extreme) return false;
            for (std::size_t j = 0; j < f.average.size(); ++j)
                if (f.average[j].value != g.average[j].value || f.average[j].per_value != g.average[j].per_value) return false;
        }
        for (std::size_t i = 0; i < p.floats.size(); ++i)
            if (p.floats[i].fixings != q.floats[i].fixings) return false;
    }
    return true;
}

// ---- rodada oficial de um netting set -----------------------------------------------
struct SetRun {
    GenericEngine engine;
    GenericResult r;
    Vas v{};
};
// Os terceiros de um netting set: os que extinguem trades e os que só mexem no câmbio
template <class Set, class F>
void for_each_third(Set& s, F&& f) {
    for (auto& t : s.trades)
        if (t.extinguisher && !t.extinguisher->own()) f(*t.extinguisher);
    for (auto& x : s.references) f(x);
}
// O netting set com as curvas de crédito do rating dele e dos terceiros
inline GenericNettingSet with_credit(const Snapshot& credit, const std::string& rating, GenericNettingSet set) {
    const auto it = credit.hazard.find(rating);
    if (it == credit.hazard.end()) throw std::invalid_argument("Netting set " + set.id + ": rating sem curva: " + rating);
    set.hazard = it->second;
    for_each_third(set, [&](Extinguisher& x) {
        const auto r = credit.hazard.find(x.rating);
        if (r == credit.hazard.end()) throw std::invalid_argument("Netting set " + set.id + ": rating da referencia " + x.name + " sem curva: " + x.rating);
        x.hazard = r->second;
    });
    return set;
}
inline GenericEngine sets_engine(const Snapshot& credit, const GenericMarket& mkt, std::vector<GenericNettingSet> sets, GenericConfig cfg) {
    if (cfg.funding != FundingScope::NettingSet)
        throw std::invalid_argument("explain: use FundingScope::NettingSet (o funding do liquido do livro nao soma)");
    cfg.own = credit.own;
    cfg.col_spread_rec = credit.col_rec;
    cfg.col_spread_post = credit.col_post;
    return GenericEngine(mkt, std::move(sets), credit.fund, std::move(cfg));
}
inline GenericEngine set_engine(const Snapshot& credit, const GenericMarket& mkt, const std::string& rating,
                                GenericNettingSet set, GenericConfig cfg) {
    std::vector<GenericNettingSet> one;
    one.push_back(with_credit(credit, rating, std::move(set)));
    return sets_engine(credit, mkt, std::move(one), std::move(cfg));
}
inline GenericResult pfe_run(const Snapshot& s, const RatedSet& n, GenericConfig cfg) {  // simulação própria, sem sensibilidades
    cfg.pfe = true, cfg.vega = cfg.path_values = false, cfg.trace.clear();
    return set_engine(s, simulation_market(s.market, *s.pfe), n.rating, n.set, std::move(cfg)).run();
}
inline std::vector<double> pfe_profile(const Snapshot& s, const RatedSet& n, const GenericConfig& cfg) { return pfe_run(s, n, cfg).sets[0].pfe; }
// A rodada oficial: VAs, deltas e vegas em `s.market`. Com `s.pfe`, o PFE vem de outra simulação.
inline SetRun official_run(const Snapshot& s, const RatedSet& n, GenericConfig cfg) {
    std::vector<double> pfe;
    const bool apart = cfg.pfe && s.pfe;
    if (apart) pfe = pfe_profile(s, n, cfg);
    cfg.pfe = cfg.pfe && !apart;
    cfg.vega = true;
    GenericEngine e = set_engine(s, s.market, n.rating, n.set, std::move(cfg));
    GenericResult r = e.run(SensMode::Hybrid);
    if (apart) r.sets[0].pfe = std::move(pfe);
    const Vas v = vas(r);
    return {std::move(e), std::move(r), v};
}

// ---- sensibilidades e variações na mesma unidade: previsto = soma do produto ------------
//   curve, credit, own_credit, borrow, lend, col_rec, col_post   por +1 bp
//   future    inclinação da curva futura da commodity             por +1 bp ao ano
//   spot                                                         por +1% relativo. Commodity: o preço em US$
//   curve_vol                                                    por +1 bp de vol normal
//   spot_vol                                                     por +1 ponto de vol (0,01), por faixa de prazo da vol
struct SensRow {
    std::string kind, factor;
    std::size_t bucket = 0;
    double tenor = 0.0;  // início do balde, em anos
    Vas value{};
};
inline double sens_unit(const std::string& kind) { return kind == "spot" || kind == "spot_vol" ? 0.01 : 1e-4; }

// Curvas de crédito dos terceiros que extinguem trades do netting set, por rating
inline std::string reference_factor(const std::string& rating) { return "ref " + rating; }
inline std::map<std::string, StepCurve> reference_curves(const GenericNettingSet& s) {
    std::map<std::string, StepCurve> m;
    for_each_third(s, [&](const Extinguisher& x) { m[x.rating] = x.hazard; });
    return m;
}

// O resultado do netting set n, como se ele tivesse rodado sozinho. As derivadas só vêm com gradients_by_set
inline GenericResult only(const GenericResult& all, std::size_t n) {
    GenericResult r;
    r.t = all.t, r.t_pfe = all.t_pfe, r.sets = {all.sets[n]}, r.funding = {all.funding[n]};
    r.cva = r.sets[0].cva, r.dva = r.sets[0].dva, r.colva = r.sets[0].colva, r.mva = r.sets[0].mva;
    r.fca = r.funding[0].fca, r.fba = r.funding[0].fba, r.fva = r.funding[0].fva;
    if (!all.by_set.empty()) {
        const SetGradients& g = all.by_set[n];
        r.dcva = g.dcva, r.ddva = g.ddva, r.dfva = g.dfva, r.dcolva = g.dcolva, r.dmva = g.dmva;
        r.vcva = g.vcva, r.vdva = g.vdva, r.vfva = g.vfva, r.vcolva = g.vcolva;
    } else if (all.sets.size() == 1) {
        r.dcva = all.dcva, r.ddva = all.ddva, r.dfva = all.dfva, r.dcolva = all.dcolva, r.dmva = all.dmva;
        r.vcva = all.vcva, r.vdva = all.vdva, r.vfva = all.vfva, r.vcolva = all.vcolva;
    }
    return r;
}

// `r`: o resultado só do netting set `set` do motor (only)
inline std::vector<SensRow> sensitivity_rows(const GenericEngine& e, const GenericResult& r, std::size_t set = 0) {
    if (r.sets.size() != 1) throw std::invalid_argument("sensitivity_rows: um netting set por vez (only)");
    std::vector<SensRow> out;
    const auto& m = e.market();
    const State* g[] = {&r.dcva, &r.ddva, &r.dfva, &r.dcolva, &r.dmva};
    const VolState* v[] = {&r.vcva, &r.vdva, &r.vfva, &r.vcolva};  // o MVA não tem vega
    auto push = [&](const char* kind, const std::string& f, std::size_t b, double t, auto&& get) {
        SensRow o{kind, f, b, t, {}};
        for (std::size_t q = 0; q < o.value.size(); ++q) o.value[q] = get(q);
        if (std::any_of(o.value.begin(), o.value.end(), [](double x) { return x != 0.0; })) out.push_back(std::move(o));
    };
    const auto cmd = dollar_commodities(m);
    for (std::size_t c = 0; c < m.curves.size(); ++c) {
        const QuotedFactor id = quoted_curve(m, cmd, c);
        const double sign = id.kind == "future" ? -1.0 : 1.0;
        std::vector<std::size_t> with{c};  // o que se move junto
        for (const auto& d : cmd)
            if (d.on_curve(c)) with.push_back(d.y);
        const bool active = std::any_of(with.begin(), with.end(), [&](std::size_t k) { return e.curve_active(k); });
        for (std::size_t j = 0; active && j < e.active_buckets(); ++j) {
            const double t = static_cast<double>(j) / 12.0;
            push(id.kind.c_str(), id.factor, j, t, [&](std::size_t q) {
                double v = 0.0;
                for (std::size_t k : with) v += g[q]->curve[k][j];
                return sign * v * 1e-4;
            });
            for (std::size_t k = 0; !r.vcva.curve.empty() && k < m.curves[c].vol.size(); ++k)
                push("curve_vol", m.curves[c].factor_name(k), j, t, [&](std::size_t q) { return q < 4 ? v[q]->curve[c][k][j] * 1e-4 : 0.0; });
        }
    }
    for (std::size_t x = 0; x < m.scalars.size(); ++x) {
        std::vector<std::size_t> with{x};
        for (const auto& d : cmd)
            if (d.X == x) with.push_back(d.C);
        if (std::none_of(with.begin(), with.end(), [&](std::size_t k) { return e.scalar_active(k); })) continue;
        push("spot", quoted_spot(m, cmd, x).factor, 0, 0.0, [&](std::size_t q) {
            double v = 0.0;
            for (std::size_t k : with) v += g[q]->scalar[k] * m.scalars[k].S0;
            return v * 0.01;
        });
        if (!e.scalar_active(x)) continue;
        for (std::size_t b = 0; !r.vcva.curve.empty() && b < m.scalars[x].vol_steps(); ++b)
            push("spot_vol", m.scalars[x].name, b, b ? m.scalars[x].vol_shape.edges[b - 1] : 0.0, [&](std::size_t q) { return q < 4 ? v[q]->sigma[x][b] * 0.01 : 0.0; });
    }
    const XvaCurves c0 = e.xva_curves().only(set);
    auto spread = [&](const char* kind, const std::string& f, const StepCurve& s, auto&& bump) {
        const auto rows = detail::profile_bumps(r, c0, s.values.size(), bump);
        for (std::size_t b = 0; b < rows.size(); ++b)
            push(kind, f, b, b ? s.edges[b - 1] : 0.0, [&](std::size_t q) { return vas(rows[b])[q]; });
    };
    const std::string& id = e.netting_sets()[set].id;
    if (credit_dependent(e.netting_sets()[set])) {
        // O crédito também muda o valor do trade e a chance de ele ainda existir: refaz a rodada, com os mesmos cenários
        const GenericNettingSet& s0 = e.netting_sets()[set];
        const Vas v0 = vas(r);
        auto credit = [&](const std::string& f, const StepCurve& s, auto&& bump) {
            for (std::size_t b = 0; b < s.values.size(); ++b) {
                const double t = b ? s.edges[b - 1] : 0.0;
                if (t >= r.t.back()) break;
                GenericNettingSet up = s0;
                bump(up, b);
                const Vas d = vas(e.with_sets({std::move(up)}).run()) - v0;
                push("credit", f, b, t, [&](std::size_t q) { return d[q]; });
            }
        };
        credit(id, s0.hazard, [](GenericNettingSet& s, std::size_t b) { s.hazard.values[b] += 1e-4 / s.lgd; });
        for (const auto& [rating, h] : reference_curves(s0))
            credit(reference_factor(rating), h, [&](GenericNettingSet& s, std::size_t b) {
                for_each_third(s, [&](Extinguisher& x) {
                    if (x.rating == rating) x.hazard.values[b] += 1e-4 / x.lgd;
                });
            });
    } else {
        spread("credit", id, c0.hazard[0], [](XvaCurves& k, std::size_t b) { k.hazard[0].values[b] += 1e-4 / k.lgd[0]; });
    }
    spread("own_credit", "own", c0.own.hazard, [](XvaCurves& k, std::size_t b) { k.own.hazard.values[b] += 1e-4 / k.own.lgd; });
    spread("borrow", "funding", c0.fund.borrow, [](XvaCurves& k, std::size_t b) { k.fund.borrow.values[b] += 1e-4; });
    spread("lend", "funding", c0.fund.lend, [](XvaCurves& k, std::size_t b) { k.fund.lend.values[b] += 1e-4; });
    spread("col_rec", "collateral", c0.col_rec, [](XvaCurves& k, std::size_t b) { k.col_rec.values[b] += 1e-4; });
    spread("col_post", "collateral", c0.col_post, [](XvaCurves& k, std::size_t b) { k.col_post.values[b] += 1e-4; });
    return out;
}

enum class Effect { Time, Fixing, Delta, Vol, Pd, Rating, Own, Funding, Exits, Entries, Margin, Other };
inline const char* effect_name(Effect e) {
    constexpr const char* n[] = {"time", "fixing", "delta", "vol", "pd", "rating", "own_credit", "funding", "exits", "entries", "margin", "other"};
    return n[static_cast<std::size_t>(e)];
}
struct MoveRow {
    Effect effect = Effect::Delta;
    std::string kind, factor;  // casam com SensRow
    std::size_t bucket = 0;
    double tenor = 0.0, previous = 0.0, current = 0.0;  // previous já rolado para hoje
    double move() const { return (current - previous) / (sens_unit(kind) * (kind == "spot" ? previous : 1.0)); }
};
inline void push_steps(std::vector<MoveRow>& out, Effect e, const char* kind, const std::string& f, const StepCurve& a,
                       const StepCurve& b, double ka = 1.0, double kb = 1.0) {
    if (a.edges != b.edges) throw std::invalid_argument("explain: faixas de " + f + " mudaram de um dia para o outro");
    for (std::size_t i = 0; i < a.values.size(); ++i)
        if (a.values[i] * ka != b.values[i] * kb)
            out.push_back({e, kind, f, i, i ? a.edges[i - 1] : 0.0, a.values[i] * ka, b.values[i] * kb});
}
// Tudo o que é comum às carteiras: mercado, crédito próprio e funding
inline std::vector<MoveRow> market_moves(const Snapshot& prev, const Snapshot& cur) {
    std::vector<MoveRow> out;
    const GenericMarket a = roll_market(prev.market, cur.day - prev.day);
    const GenericMarket& b = cur.market;
    if (a.curves.size() != b.curves.size() || a.scalars.size() != b.scalars.size())
        throw std::invalid_argument("explain: os dois dias precisam dos mesmos fatores de mercado");
    auto vec = [&](Effect e, const char* kind, const std::string& f, const std::vector<double>& x, const std::vector<double>& y) {
        if (x.size() != y.size()) throw std::invalid_argument("explain: " + f + " mudou de tamanho");
        for (std::size_t j = 0; j < x.size(); ++j)
            if (x[j] != y[j]) out.push_back({e, kind, f, j, static_cast<double>(j) / 12.0, x[j], y[j]});
    };
    const auto cmd = dollar_commodities(a);
    // os níveis da commodity saem de contas (C / X, f_USD - y): a diferença de arredondamento não é variação
    auto quoted = [&](const QuotedFactor& x, QuotedFactor y) {
        const bool computed = x.kind == "future" || std::any_of(cmd.begin(), cmd.end(), [&](const auto& d) { return x.kind == "spot" && d.code == x.factor; });
        for (std::size_t j = 0; computed && x.level.size() == y.level.size() && j < x.level.size(); ++j)
            if (std::fabs(x.level[j] - y.level[j]) <= 1e-13 * std::max(1.0, std::fabs(x.level[j]))) y.level[j] = x.level[j];
        vec(Effect::Delta, x.kind.c_str(), x.factor, x.level, y.level);
    };
    for (std::size_t c = 0; c < a.curves.size(); ++c) {
        const auto &p = a.curves[c], &q = b.curves[c];
        if (p.name != q.name || p.base_curve != q.base_curve || p.discounted_by != q.discounted_by || p.vol.size() != q.vol.size())
            throw std::invalid_argument("explain: curva " + p.name + " mudou de definicao");
        quoted(quoted_curve(a, cmd, c), quoted_curve(b, cmd, c));
        for (std::size_t k = 0; k < p.vol.size(); ++k) vec(Effect::Vol, "curve_vol", p.factor_name(k), p.vol[k], q.vol[k]);
    }
    for (std::size_t x = 0; x < a.scalars.size(); ++x) {
        const auto &p = a.scalars[x], &q = b.scalars[x];
        if (p.name != q.name) throw std::invalid_argument("explain: ativo " + p.name + " mudou de posicao");
        quoted(quoted_spot(a, cmd, x), quoted_spot(b, cmd, x));
        auto term = [](const ScalarRiskFactors& s) {
            StepCurve c{s.vol_shape.edges, {}};
            for (std::size_t i = 0; i < s.vol_steps(); ++i) c.values.push_back(s.sigma(i));
            return c;
        };
        push_steps(out, Effect::Vol, "spot_vol", p.name, term(p), term(q));
    }
    push_steps(out, Effect::Own, "own_credit", "own", prev.own.hazard, cur.own.hazard, prev.own.lgd, cur.own.lgd);
    push_steps(out, Effect::Funding, "borrow", "funding", prev.fund.borrow, cur.fund.borrow);
    push_steps(out, Effect::Funding, "lend", "funding", prev.fund.lend, cur.fund.lend);
    push_steps(out, Effect::Funding, "col_rec", "collateral", prev.col_rec, cur.col_rec);
    push_steps(out, Effect::Funding, "col_post", "collateral", prev.col_post, cur.col_post);
    return out;
}
// Spread de CDS do netting set: primeiro a curva do rating de ontem anda, depois troca o rating
inline std::vector<MoveRow> credit_moves(const Snapshot& prev, const RatedSet& p, const Snapshot& cur, const RatedSet* c) {
    std::vector<MoveRow> out;
    const double la = p.set.lgd, lb = c ? c->set.lgd : la;
    const StepCurve &old0 = prev.hazard.at(p.rating), &old1 = cur.hazard.at(p.rating);
    push_steps(out, Effect::Pd, "credit", p.set.id, old0, old1, la, lb);
    std::map<std::string, double> refs;
    for_each_third(p.set, [&](const Extinguisher& x) { refs[x.rating] = x.lgd; });
    for (const auto& [rating, lgd] : refs)
        push_steps(out, Effect::Pd, "credit", reference_factor(rating), prev.hazard.at(rating), cur.hazard.at(rating), lgd, lgd);
    if (c && c->rating != p.rating) push_steps(out, Effect::Rating, "credit", p.set.id, old1, cur.hazard.at(c->rating), lb, lb);
    return out;
}

// ---- o explain de um netting set --------------------------------------------------------
struct ExplainRow {
    Effect effect = Effect::Time;
    std::string factor;
    Vas actual{}, predicted{}, convexity{};
    bool hedgeable = false;  // tem previsto (e portanto slippage)
};
struct Event {
    std::string type, detail;
};
// Os arquivos do dia e os termos que saem deles. Zero = o netting set não existe naquela rodada
struct DayFiles {
    Vas standard_prev{}, theta{}, market{}, pd{}, pos{}, standard{};
    // sensibilidade de D-1 x (hoje - ontem já rolado para hoje): curvas de juros; câmbio, ativos e commodities (preço e curva
    // futura); vols; funding e colateral
    Vas hedge_dv01{}, hedge_spot{}, hedge_vega{}, hedge_funding{};
    Vas delta() const { return standard - standard_prev; }
    Vas explain_theta() const { return theta - standard_prev; }
    Vas explain_market() const { return market - theta; }
    Vas explain_pd() const { return pd - theta; }
    Vas explain_pos() const { return standard - pos; }
    Vas cross() const { return delta() - explain_theta() - explain_market() - explain_pd() - explain_pos(); }
    Vas slippage() const { return explain_market() - hedge_dv01 - hedge_spot; }  // hedges de D-1: DV01 e câmbio
};
struct SetExplain {
    std::string id;
    Vas previous{}, current{};
    DayFiles files;
    std::vector<ExplainRow> rows;
    std::vector<Event> events;
    std::size_t runs = 0;  // simulações extras, além das oficiais
};

inline bool same_csa(const std::optional<Csa>& a, const std::optional<Csa>& b) {
    return a.has_value() == b.has_value() && (!a || a->same_terms(*b));
}

// p, pr: netting set e rodada oficial de D-1 (nulos se ele é novo). c, cr: idem de D (nulos se saiu).
inline SetExplain explain_set(const Snapshot& prev, const RatedSet* p, const SetRun* pr, const Snapshot& cur,
                              const RatedSet* c, const SetRun* cr, const std::vector<MoveRow>& mkt_moves, GenericConfig cfg) {
    SetExplain o;
    o.id = p ? p->set.id : c->set.id;
    if (pr) o.previous = pr->v;
    if (cr) o.current = cr->v;
    DayFiles& files = o.files;
    files.standard_prev = o.previous, files.standard = o.current;
    if (!p) {
        o.rows.push_back({Effect::Entries, "", o.current});
        o.events.push_back({"new_set", c->rating});
        return o;
    }
    cfg.pfe = cfg.vega = false;
    using Key = std::tuple<std::string, std::string, std::size_t>;
    auto index = [](const std::vector<SensRow>& v) {
        std::map<Key, Vas> m;
        for (const auto& s : v) m[{s.kind, s.factor, s.bucket}] = s.value;
        return m;
    };
    const auto i0 = index(sensitivity_rows(pr->engine, pr->r));

    for (const auto& m : mkt_moves) {
        const auto it = i0.find({m.kind, m.factor, m.bucket});
        if (it == i0.end() || m.effect == Effect::Own) continue;  // o nosso crédito é do arquivo pd
        add(m.kind == "curve" ? files.hedge_dv01 : m.kind == "spot" || m.kind == "future" ? files.hedge_spot : m.effect == Effect::Vol ? files.hedge_vega : files.hedge_funding, it->second, m.move());
    }
    const int days = cur.day - prev.day;
    const GenericMarket rolled = roll_market(prev.market, days);
    auto aged = [&](const GenericMarket& fix, const OfficialFixings* official = nullptr) {
        GenericNettingSet s = p->set;
        s.trades.clear();
        if (s.margin) s.margin = roll_margin(*s.margin, days);
        for (const auto& t : p->set.trades)
            if (auto a = age(t, days, fix, prev.market, official, cur.day)) s.trades.push_back(std::move(*a));
        return s;
    };
    // Os fixings do intervalo: primeiro no nível de ontem, depois no spot de hoje (junto com cada fator), por fim o oficial
    const GenericNettingSet before = aged(rolled), at_spot = aged(cur.market), book = aged(cur.market, &cur.fixings);
    const bool fixes = !same_fixings(before, at_spot);
    auto find = [](const std::vector<GenericTrade>& v, const std::string& id) {
        return std::any_of(v.begin(), v.end(), [&](const GenericTrade& t) { return t.id == id; });
    };
    for (const auto& t : p->set.trades)
        if (!find(book.trades, t.id)) o.events.push_back({"matured", t.id});

    Vas at = o.previous;
    auto step = [&](Effect e, std::string f, const Vas& v) -> ExplainRow& {
        o.rows.push_back({e, std::move(f), v - at});
        at = v;
        return o.rows.back();
    };
    if (book.trades.empty()) {  // tudo venceu: theta, market e pd valem zero
        step(Effect::Time, "", {});
    } else {
        ++o.runs;
        {
            const GenericEngine e = set_engine(prev, rolled, p->rating, before, cfg);
            const GenericResult r = e.run();
            files.theta = vas(r);
            step(Effect::Time, "", files.theta);
            // arquivo pd: curvas de default (a nossa também), rating e LGD de hoje, sobre o theta
            const std::string& rating = c ? c->rating : p->rating;
            const double lgd = c ? c->set.lgd : p->set.lgd;
            if (credit_dependent(before)) {
                Snapshot k = prev;
                k.hazard = cur.hazard, k.own = cur.own;
                GenericNettingSet s = before;
                s.lgd = lgd;
                ++o.runs;
                files.pd = vas(set_engine(k, rolled, rating, std::move(s), cfg).run());
            } else {
                XvaCurves x = e.xva_curves();
                x.hazard[0] = cur.hazard.at(rating), x.lgd[0] = lgd, x.own = cur.own;
                files.pd = vas(integrate(r, x).total);
            }
        }

        // previsto: sensibilidades de ontem x variação, pela mesma conta que se faz sobre o armazenamento
        auto product = [](const std::map<Key, Vas>& s, const std::vector<MoveRow>& mv, Effect e, const std::string* f) {
            Vas v{};
            for (const auto& m : mv)
                if (m.effect == e && (!f || m.factor == *f))
                    if (const auto it = s.find({m.kind, m.factor, m.bucket}); it != s.end()) add(v, it->second, m.move());
            return v;
        };

        // Delta: um fator por vez, na ordem do mercado
        std::optional<GenericEngine> base = set_engine(prev, rolled, p->rating, before, cfg);
        State st = base->state();
        const auto cmd = dollar_commodities(rolled);
        // com fixing no intervalo, o ativo pode ter pesado ontem e não depender mais de nada hoje
        auto curve_on = [&](std::size_t k) { return base->curve_active(k) || (fixes && pr->engine.curve_active(k)); };
        auto scalar_on = [&](std::size_t x) { return base->scalar_active(x) || (fixes && pr->engine.scalar_active(x)); };
        GenericMarket level = rolled;
        auto with_fixings = [&](const GenericNettingSet& s) { base = set_engine(prev, rolled, p->rating, s, cfg); };
        std::vector<std::size_t> delta_rows;
        auto near = [](double a, double b) { return std::fabs(a - b) <= 1e-13 * std::max(1.0, std::fabs(a)); };
        auto delta = [&](const std::string& f) {
            ++o.runs;
            if (fixes) {
                for (std::size_t k = 0; k < level.curves.size(); ++k) (level.curves[k].derived() ? level.curves[k].spread : level.curves[k].f0) = st.curve[k];
                for (std::size_t x = 0; x < level.scalars.size(); ++x) level.scalars[x].S0 = st.scalar[x];
                with_fixings(aged(level));
            }
            ExplainRow& r = step(Effect::Delta, f, vas(base->run(SensMode::None, &st)));
            r.hedgeable = true;
            r.predicted = product(i0, mkt_moves, Effect::Delta, &f);
            delta_rows.push_back(o.rows.size() - 1);
        };
        for (std::size_t k = 0; k < rolled.curves.size(); ++k) {
            const auto& q = cur.market.curves[k];
            const auto& to = q.derived() ? q.spread : q.f0;
            bool on = curve_on(k), future = false;
            for (const auto& d : cmd) on |= d.on_curve(k) && curve_on(d.y), future |= d.y == k;
            const bool same = future ? std::equal(to.begin(), to.end(), st.curve[k].begin(), st.curve[k].end(), near) : st.curve[k] == to;
            if (!on || same) continue;
            for (const auto& d : cmd)  // o juro em dólar anda com os futuros parados
                if (d.on_curve(k))
                    for (std::size_t j = 0; j < to.size(); ++j) st.curve[d.y][j] += to[j] - st.curve[k][j];
            st.curve[k] = to;
            delta(quoted_curve(rolled, cmd, k).factor);
        }
        for (std::size_t x = 0; x < rolled.scalars.size(); ++x) {
            const double to = cur.market.scalars[x].S0;
            bool on = scalar_on(x), dollar_price = false;
            for (const auto& d : cmd) on |= d.X == x && scalar_on(d.C), dollar_price |= d.C == x;
            if (!on || (dollar_price ? near(to, st.scalar[x]) : st.scalar[x] == to)) continue;
            for (const auto& d : cmd)  // o dólar anda com o preço em US$ parado
                if (d.X == x) st.scalar[d.C] *= to / st.scalar[x];
            st.scalar[x] = to;
            delta(quoted_spot(rolled, cmd, x).factor);
        }
        if (!same_fixings(at_spot, book)) {
            ++o.runs;
            with_fixings(book);
            step(Effect::Fixing, "", vas(base->run(SensMode::None, &st)));
        }

        // Vol, e as sensibilidades no fim do movimento
        GenericConfig full = cfg;
        full.vega = true;
        const GenericEngine moved = set_engine(prev, cur.market, p->rating, book, full);
        GenericResult end = moved.run(SensMode::Hybrid);
        ++o.runs;
        const auto i1 = index(sensitivity_rows(moved, end));
        auto curved = [&](ExplainRow& r, const std::string* f) {
            r.convexity = product(i1, mkt_moves, r.effect, f);
            add(r.convexity, r.predicted, -1.0);
            for (double& x : r.convexity) x *= 0.5;
        };
        ExplainRow& vol = step(Effect::Vol, "", vas(end));
        vol.hedgeable = true;
        vol.predicted = product(i0, mkt_moves, Effect::Vol, nullptr);
        curved(vol, nullptr);
        for (std::size_t k : delta_rows) curved(o.rows[k], &o.rows[k].factor);

        {  // arquivo market: o degrau da vol, com o funding de hoje
            XvaCurves x = moved.xva_curves();
            x.fund = cur.fund, x.col_rec = cur.col_rec, x.col_post = cur.col_post;
            files.market = vas(integrate(end, x).total);
        }

        // Crédito e funding: só reintegra os perfis. Com extinguisher, o crédito refaz os perfis também
        XvaCurves x = moved.xva_curves();
        const auto cm = credit_moves(prev, *p, cur, c);
        auto spread = [&](Effect e, const std::string& f, const std::vector<MoveRow>& mv, const std::string* only) {
            ExplainRow& r = step(e, f, vas(integrate(end, x).total));
            r.hedgeable = true;
            r.predicted = product(i0, mv, e, only);
        };
        auto credit = [&](const std::string& rating) {
            x.hazard[0] = cur.hazard.at(rating);
            if (c) x.lgd[0] = c->set.lgd;
            if (!credit_dependent(book)) return;
            Snapshot k = prev;
            k.hazard = cur.hazard;
            GenericNettingSet b = book;
            b.lgd = x.lgd[0];
            end = set_engine(k, cur.market, rating, std::move(b), cfg).run();
            ++o.runs;
        };
        credit(p->rating);
        spread(Effect::Pd, "", cm, nullptr);
        if (c && c->rating != p->rating) {
            credit(c->rating);
            spread(Effect::Rating, p->rating + ">" + c->rating, cm, nullptr);
            o.events.push_back({"rating", p->rating + " > " + c->rating});
        }
        x.own = cur.own;
        spread(Effect::Own, "", mkt_moves, nullptr);
        const std::string fund = "funding", col = "collateral";
        x.fund = cur.fund;
        spread(Effect::Funding, fund, mkt_moves, &fund);
        x.col_rec = cur.col_rec, x.col_post = cur.col_post;
        spread(Effect::Funding, col, mkt_moves, &col);
    }

    // Posição, com o mercado e o crédito de hoje
    files.pos = at;
    if (!c) {
        step(Effect::Exits, "", {});
        o.events.push_back({"closed_set", ""});
        return o;
    }
    auto value = [&](const GenericNettingSet& s) -> Vas {
        if (s.trades.empty()) return {};
        ++o.runs;
        return vas(set_engine(cur, cur.market, c->rating, s, cfg).run());
    };
    GenericNettingSet s = book;
    s.lgd = c->set.lgd;
    std::erase_if(s.trades, [&](const GenericTrade& t) {
        const bool out = !find(c->set.trades, t.id);
        if (out) o.events.push_back({"terminated", t.id});
        return out;
    });
    if (s.trades.size() != book.trades.size()) step(Effect::Exits, "", value(s));
    const std::size_t kept = s.trades.size();
    for (const auto& t : c->set.trades)
        if (!find(p->set.trades, t.id)) s.trades.push_back(t), o.events.push_back({"new", t.id});
    if (s.trades.size() != kept) step(Effect::Entries, "", value(s));
    if (!same_margin(s.margin, c->set.margin)) {  // o perfil de hoje no lugar do de ontem. Nos arquivos, fica em pos
        s.margin = c->set.margin;
        step(Effect::Margin, "", value(s)), o.events.push_back({"margin", ""});
    }
    if (!same_csa(p->set.csa, c->set.csa)) o.events.push_back({"csa", ""});
    step(Effect::Other, "", o.current);
    return o;
}

}  // namespace qf::xa::gmc
