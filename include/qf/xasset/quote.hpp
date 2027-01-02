#pragma once
// =============================================================================
//  Cotação intraday: o que trades novos fazem com o XVA de um netting set
// =============================================================================
//
//     incremental = XVA(trades existentes + novos) - XVA(existentes)        é o que se cobra
//     isolado     = XVA(só os novos, com o mesmo CSA)                       referência: sem netting
//
//  As duas rodadas usam os mesmos cenários (stable_draws). Por isso a diferença vale CENÁRIO A
//  CENÁRIO, e dá para tirar percentis do FVA incremental, não só a média.
//
//  MÉDIA x PERCENTIL x ERRO PADRÃO. A média é o preço: o custo esperado de financiar os trades. Os
//  percentis dizem o quanto esse custo varia com o mercado (FVA alto = caro); cobrar um percentil
//  acima da média é pôr uma margem de risco. O erro padrão é outra coisa: a imprecisão da média por
//  ter poucos cenários.
//
//  CENÁRIOS. O choque atinge o netting set inteiro, com e sem os novos: a pergunta é quanto custaria
//  a MESMA cotação se o mercado, o funding ou o rating mudassem. Rating e funding só reintegram os
//  perfis; choque de mercado custa duas simulações sem deltas.

#include <chrono>
#include <utility>

#include "qf/xasset/capital_view.hpp"
#include "qf/xasset/wrong_way.hpp"

namespace qf::xa::gmc {

struct QuoteTrade {
    GenericTrade trade;
    std::string product;
    double notional = 0.0, maturity = 0.0;  // para converter a cobrança em bp ao ano
    std::vector<std::pair<int, double>> balance;  // saldo a partir de cada dia útil; vazio: o notional até o fim
};

struct Shock {
    std::string name;
    std::string rating;                   // vazio: o do netting set
    double rates_bp = 0.0;                // paralelo na curva do numerário
    double fx_pct = 0.0;                  // relativo, em todos os câmbios
    double vol_pct = 0.0;                 // relativo, em todas as vols
    double funding_bp = 0.0;              // captação e aplicação
    double default_fx_pct = 0.0;          // salto a mais do dólar no default do cliente (compõe com o que já houver)
    double commodity_pct = 0.0;           // relativo, no preço em dólar de todas as commodities
    double commodity_corr = 0.0;          // somado à correlação entre o preço em dólar de cada commodity e o dólar
    double reference_pct = 0.0;           // CDS: relativo, na hazard de todas as referências (quase o mesmo que no spread)
    std::optional<double> joint = {};     // CDS: no lugar da chance de a referência quebrar junto com o cliente
    bool market() const { return reference_pct != 0.0 || rates_bp != 0.0 || fx_pct != 0.0 || vol_pct != 0.0 || commodity_pct != 0.0 || commodity_corr != 0.0; }
};
// Correlação entre c (US$) e o dólar X, somada de `by`. A vol de c e as correlações dela com os outros fatores ficam: muda
// a vol do preço em reais C = c X, que o motor simula, e as correlações de C
inline void shift_commodity_corr(GenericMarket& m, const std::string& pair, double by) {
    auto& C = m.scalars[m.scalar(pair)];
    const auto& X = m.scalars[m.scalar(C.jumps_with)];
    const double sC = C.vol, sX = X.vol, both = m.corr.rho(C.name, X.name) * sC * sX, sc = std::sqrt(sC * sC + sX * sX - 2.0 * both);
    const double rho = std::clamp((both - sX * sX) / (sc * sX) + by, -0.95, 0.95);
    auto composite = [&](double x) { return std::sqrt(sc * sc + x * x + 2.0 * rho * sc * x); };
    const double s = composite(sX), moved = rho * sc * sX - (both - sX * sX);  // outra commodity também está em reais: a covariância com ela anda
    for (const auto& [name, at] : m.corr.index()) {
        if (name == C.name) continue;
        const double r = name == X.name ? (sc * rho + sX) / s : sC * m.corr.rho(C.name, name) / s + (m.commodities.count(name) ? moved / (s * m.scalars[m.scalar(name)].vol) : 0.0);
        m.corr.set(C.name, name, r);
    }
    if (!C.vol_shape.values.empty()) {  // a vol do dólar muda com o prazo
        std::vector<double> v;
        for (std::size_t b = 0; b < X.vol_steps(); ++b) v.push_back(composite(X.sigma(b)));
        set_vol_term(C, X.vol_shape.edges, v);
    } else {
        C.vol = s;
    }
}
// Juros e câmbio de hoje valem para os VAs e para o PFE. O choque de vol é na vol dos preços: a histórica do PFE
// (Snapshot::pfe) não se mexe porque a opção ficou mais cara.
inline Snapshot shocked(Snapshot s, const Shock& k) {
    for (auto& c : s.market.curves) {
        if (c.name == s.market.numeraire)
            for (double& f : c.f0) f += k.rates_bp * 1e-4;
        if (!c.credit_of.empty())
            for (double& f : c.f0) f *= 1.0 + 0.01 * k.reference_pct;
        for (auto& row : c.vol)
            for (double& v : row) v *= 1.0 + 0.01 * k.vol_pct;
    }
    for (auto& x : s.market.scalars) {
        if (x.drift.rate_differential && x.name != "IPCA") x.S0 *= 1.0 + 0.01 * k.fx_pct;  // o índice de preços usa o mesmo drift, mas não é câmbio. Commodity está em reais: sobe com o dólar
        if (s.market.commodities.count(x.name)) x.S0 *= 1.0 + 0.01 * k.commodity_pct;
        x.vol *= 1.0 + 0.01 * k.vol_pct;
    }
    if (k.commodity_corr != 0.0)
        for (const auto& [pair, info] : s.market.commodities) shift_commodity_corr(s.market, pair, k.commodity_corr);
    for (double& v : s.fund.borrow.values) v += k.funding_bp * 1e-4;
    for (double& v : s.fund.lend.values) v += k.funding_bp * 1e-4;
    return s;
}

inline GenericNettingSet with_default_jump(GenericNettingSet s, const Shock& k) {
    if (k.default_fx_pct == 0.0) return s;
    if (s.fx_jump.scalar.empty()) s.fx_jump.scalar = "USDBRL";
    s.fx_jump.size = (1.0 + s.fx_jump.size) * (1.0 + 0.01 * k.default_fx_pct) - 1.0;
    return s;
}

inline GenericNettingSet with_joint(GenericNettingSet s, const Shock& k) {
    for (auto& t : s.trades)
        if (k.joint && t.reference) t.reference->joint = *k.joint;
    return s;
}

// Ratings do melhor para o pior, pela PD acumulada em 5 anos
inline std::vector<std::string> rating_scale(const Snapshot& s) {
    std::vector<std::string> r;
    for (const auto& [name, h] : s.hazard) r.push_back(name);
    std::sort(r.begin(), r.end(), [&](const std::string& a, const std::string& b) {
        return s.hazard.at(a).integral(5.0) < s.hazard.at(b).integral(5.0);
    });
    return r;
}
inline std::vector<Shock> standard_shocks(const Snapshot& s, const std::string& rating) {
    const auto r = rating_scale(s);
    const auto it = std::find(r.begin(), r.end(), rating);
    if (it == r.end()) throw std::invalid_argument("cotacao: rating sem curva: " + rating);
    std::vector<Shock> out;
    if (it != r.begin()) out.push_back({"Rating um degrau melhor", *(it - 1)});
    const bool worse = it + 1 != r.end();
    if (worse) out.push_back({"Rating um degrau pior", *(it + 1)});
    out.push_back({"Juros +100 bp", "", 100.0});
    out.push_back({"Juros -100 bp", "", -100.0});
    out.push_back({"Câmbio +10%", "", 0.0, 10.0});
    out.push_back({"Câmbio -10%", "", 0.0, -10.0});
    out.push_back({"Vols +20%", "", 0.0, 0.0, 20.0});
    out.push_back({"Funding +25 bp", "", 0.0, 0.0, 0.0, 25.0});
    out.push_back({"Estresse combinado", worse ? *(it + 1) : "", 200.0, 20.0, 30.0, 50.0});
    // o salto não mexe no preço de mercado de hoje: só em quanto se perde quando o cliente quebra
    if (std::any_of(s.market.scalars.begin(), s.market.scalars.end(), [](const auto& x) { return x.name == "USDBRL"; }))
        out.push_back({"Dólar +20% no default do cliente", "", 0.0, 0.0, 0.0, 0.0, 20.0});
    return out;
}

struct Distribution {
    double mean = 0.0, std_error = 0.0, sd = 0.0;
    std::vector<double> levels, values;  // percentis
    double lo = 0.0, hi = 0.0;           // faixa do histograma; as pontas acumulam o que passa dela
    std::vector<double> bins;            // fração dos cenários
};
inline Distribution distribution(std::vector<double> x, bool antithetic) {
    Distribution d;
    if (x.empty()) return d;
    const double n = static_cast<double>(x.size());
    for (double v : x) d.mean += v / n;
    for (double v : x) d.sd += (v - d.mean) * (v - d.mean) / n;
    d.sd = std::sqrt(d.sd);
    const std::size_t legs = antithetic ? 2 : 1, draws = x.size() / legs;  // o par -Z não é independente
    double s2 = 0.0;
    for (std::size_t p = 0; p < draws; ++p) {
        double m = 0.0;
        for (std::size_t q = 0; q < legs; ++q) m += x[p * legs + q] / static_cast<double>(legs);
        s2 += (m - d.mean) * (m - d.mean);
    }
    d.std_error = draws > 1 ? std::sqrt(s2 / static_cast<double>(draws) / static_cast<double>(draws - 1)) : 0.0;
    std::sort(x.begin(), x.end());
    auto at = [&](double p) {  // interpolação linear entre as estatísticas de ordem
        const double k = p / 100.0 * (n - 1.0);
        const auto i = static_cast<std::size_t>(k);
        return i + 1 < x.size() ? x[i] + (k - static_cast<double>(i)) * (x[i + 1] - x[i]) : x.back();
    };
    d.levels = {1, 5, 10, 25, 50, 75, 90, 95, 97.5, 99};
    for (double p : d.levels) d.values.push_back(at(p));
    d.lo = at(0.5), d.hi = at(99.5);
    d.bins.assign(d.hi > d.lo ? 40 : 1, 0.0);
    const double width = (d.hi - d.lo) / static_cast<double>(d.bins.size());
    for (double v : x) {
        const double k = width > 0.0 ? std::clamp((v - d.lo) / width, 0.0, static_cast<double>(d.bins.size() - 1)) : 0.0;
        d.bins[static_cast<std::size_t>(k)] += 1.0 / n;
    }
    return d;
}

struct ShockResult {
    Shock shock;
    Vas incremental{};
};
// Segundos de cada parte. VAs e gregas saem da mesma passada; o que separa os dois é o tempo da mesma simulação sem
// gregas, medido nos cenários de estresse que a refazem. Sem nenhum desses cenários, `split` é falso e os dois ficam em `va`.
struct QuoteTiming {
    double pfe = 0.0, va = 0.0, greeks = 0.0, stress = 0.0;
    bool pfe_apart = false;  // PFE em simulação própria; senão, sai junto com os VAs
    std::size_t stress_runs = 0;  // simulações refeitas nos cenários
    double sweep = 0.0;           // a passada oficial: VAs e gregas
    bool split = false;
};
struct Quote {
    QuoteTiming timing;
    Vas before{}, after{}, alone{};
    Vas incremental() const { return after - before; }
    double mtm_before = 0.0, mtm_new = 0.0;
    double bp_value = 0.0;  // valor de 1 bp ao ano sobre os notionais dos novos, descontado e sem risco de crédito
    Distribution fva;       // do FVA incremental, por cenário
    std::vector<SensRow> sens_before, sens_after;
    std::size_t dates = 0;  // datas de exposição da simulação. Os perfis saem só nos meses
    std::vector<double> t, epe_before, epe_after, ene_before, ene_after, pfe_before, pfe_after, pfe_alone;
    std::vector<ShockResult> scenarios;
    JumpLadder jumps_before, jumps_after;  // o netting set sem e com os trades novos
    CapitalRow capital_before, capital_after;  // idem. Como se o netting set fosse a única contraparte do banco: sem diversificação no CVA
};

// Um perfil por data de exposição, só nos meses: a grade do CSA pode ter outras datas no meio
inline std::vector<double> at_months(const GenericResult& r, const std::vector<double>& v) {
    std::vector<double> o;
    for (std::size_t e = 0; e < v.size(); ++e)
        if (std::lround(r.t[e] * kDaysPerYear) % kDaysPerBucket == 0) o.push_back(v[e]);
    return o;
}

// Os netting sets de uma cotação: o existente, com os trades novos, e só os novos
struct QuotedSets {
    RatedSet set, with, only;
    bool existing() const { return !set.set.trades.empty(); }
};
inline QuotedSets quoted_sets(RatedSet set, const std::vector<QuoteTrade>& trades) {
    if (trades.empty()) throw std::invalid_argument("cotacao: sem trades novos");
    // Só se conhece o perfil de margem da carteira de hoje, e não o que os trades novos fariam com ele: o MVA fica fora
    set.set.margin.reset();
    // O salto do câmbio no default de um terceiro vale para a carteira antes e depois: sem isso, o risco que ele traz
    // aos trades antigos cairia na conta dos novos
    for (const auto& q : trades)
        if (const auto& x = q.trade.extinguisher; x && !x->own() && x->fx_jump.on()) set.set.references.push_back(*x);
    RatedSet with = set, only = set;
    only.set.trades.clear();
    only.set.balance.reset();
    for (const auto& q : trades) {
        for (const auto& t : with.set.trades)
            if (t.id == q.trade.id) throw std::invalid_argument("cotacao: ja existe um trade " + q.trade.id);
        with.set.trades.push_back(q.trade), only.set.trades.push_back(q.trade);
    }
    return {std::move(set), std::move(with), std::move(only)};
}
inline GenericConfig quote_config(GenericConfig cfg) {
    cfg.stable_draws = cfg.event_nodes = true;
    return cfg;
}
inline GenericConfig plain_config(GenericConfig cfg) {  // só os VAs
    cfg.pfe = cfg.vega = cfg.path_values = false;
    return cfg;
}

// Os VAs incrementais em cada cenário. `a` e `b`: a rodada base, com e sem os trades novos (b nulo: cliente novo).
struct Stress {
    std::vector<ShockResult> scenarios;
    JumpLadder before, after;          // a escada do salto do dólar no default. Sem choques pedidos, ou sem dólar no mercado, vazia
    double seconds = 0.0, full = 0.0;  // o total, e a média dos cenários que refazem a simulação
    std::size_t runs = 0;
};
inline Stress stress_scenarios(const Snapshot& market, const RatedSet& set, const RatedSet& with, const GenericResult& a,
                               const GenericResult* b, const std::vector<Shock>& shocks, const GenericConfig& plain) {
    Stress o;
    std::size_t complete = 0;
    for (const Shock& k : shocks) {
        const auto t0 = std::chrono::steady_clock::now();
        const Snapshot s = shocked(market, k);
        const std::size_t runs = o.runs;
        const std::string& rating = k.rating.empty() ? set.rating : k.rating;
        auto value = [&](const RatedSet& n, const GenericResult& r) {
            const GenericEngine e = set_engine(s, s.market, rating, with_joint(with_default_jump(n.set, k), k), plain);
            if (!(k.market() || (k.joint && has_reference(n.set)) || k.default_fx_pct != 0.0 || (!k.rating.empty() && credit_dependent(n.set)))) return vas(integrate(r, e.xva_curves()).total);
            ++o.runs;
            return vas(e.run());
        };
        Vas v = value(with, a);
        if (b) v = v - value(set, *b);
        o.scenarios.push_back({k, v});
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        o.seconds += took;
        if (o.runs - runs == (b ? 2u : 1u)) o.full += took, ++complete;
    }
    if (complete) o.full /= static_cast<double>(complete);
    if (!shocks.empty() && std::any_of(market.market.scalars.begin(), market.market.scalars.end(), [](const auto& x) { return x.name == "USDBRL"; })) {
        const auto t0 = std::chrono::steady_clock::now();
        o.after = jump_ladder(market, with, a, plain);
        if (b) o.before = jump_ladder(market, set, *b, plain);
        o.runs += o.before.runs + o.after.runs;
        o.seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }
    return o;
}
// Só os cenários, sem gregas nem PFE: a parte lenta da cotação, para calcular à parte. Dá os mesmos números.
inline Stress price_stress(const Snapshot& market, RatedSet existing, const std::vector<QuoteTrade>& trades, const GenericConfig& cfg,
                           const std::vector<Shock>& shocks) {
    const QuotedSets n = quoted_sets(std::move(existing), trades);
    const GenericConfig plain = plain_config(quote_config(cfg));
    auto base = [&](const RatedSet& x) { return set_engine(market, market.market, x.rating, x.set, plain).run(); };
    std::optional<GenericResult> b;
    if (n.existing()) b = base(n.set);
    return stress_scenarios(market, n.set, n.with, base(n.with), b ? &*b : nullptr, shocks, plain);
}

// `existing_set`: sem trades, é cliente novo. Sem choques, sai tudo menos os cenários (price_stress os calcula à parte). O choque `base` já vale para tudo.
inline Quote price_quote(const Snapshot& market, RatedSet existing_set, const std::vector<QuoteTrade>& trades, GenericConfig cfg,
                         const std::vector<Shock>& shocks) {
    cfg = quote_config(std::move(cfg));
    cfg.path_values = true;
    const QuotedSets sets = quoted_sets(std::move(existing_set), trades);
    const RatedSet &set = sets.set, &with = sets.with, &only = sets.only;
    Quote o;
    using clock = std::chrono::steady_clock;
    auto lap = [t = clock::now()]() mutable {  // segundos desde a chamada anterior
        const auto t0 = std::exchange(t, clock::now());
        return std::chrono::duration<double>(t - t0).count();
    };
    double swept = 0.0;  // passadas oficiais: VAs e gregas juntos
    o.timing.pfe_apart = cfg.pfe && market.pfe;
    const bool existing = sets.existing();
    // Sem set.balance, o colateral de hoje é o exigido em V(0), já com os novos. Ao par (V = 0) dá no mesmo;
    // com upfront relevante, informe o saldo que existe de fato.
    auto official = [&](const RatedSet& n) {
        lap();
        std::vector<double> pfe;
        GenericConfig c = cfg;
        if (o.timing.pfe_apart) pfe = pfe_profile(market, n, cfg), c.pfe = false, o.timing.pfe += lap();
        SetRun r = official_run(market, n, c);
        if (o.timing.pfe_apart) r.r.sets[0].pfe = std::move(pfe);
        swept += lap();
        return r;
    };
    std::optional<SetRun> b;
    if (existing) {
        b = official(set);
        o.before = b->v;
        o.mtm_before = b->engine.dump_path(0).mtm[0];
        lap();
        o.sens_before = sensitivity_rows(b->engine, b->r);
        o.timing.greeks += lap();
    }
    const SetRun a = official(with);
    o.after = a.v;
    o.capital_after = capital_rows(market, {{&with, &a}})[0];
    if (b) {  // os dois pelo mesmo método: senão a diferença misturaria trade e método
        o.capital_before = capital_rows(market, {{&set, &*b}}, o.capital_after.method == "epe")[0];
    }
    o.sens_after = sensitivity_rows(a.engine, a.r);
    o.timing.greeks += lap();

    std::vector<double> x(a.r.paths.size());
    for (std::size_t s = 0; s < x.size(); ++s) x[s] = a.r.paths[s][2] - (b ? b->r.paths[s][2] : 0.0);
    o.fva = distribution(std::move(x), cfg.antithetic);

    o.t.assign(a.r.t.begin(), a.r.t.end() - 1);
    o.dates = o.t.size();
    o.t = at_months(a.r, o.t);
    auto curve = [&](const GenericResult* r, auto&& get) {  // o existente pode vencer antes
        std::vector<double> v = r ? get(*r) : std::vector<double>{};
        v.resize(o.t.size(), 0.0);
        return v;
    };
    const GenericResult *rb = b ? &b->r : nullptr, *ra = &a.r;
    auto epe = [](const GenericResult& r) { return at_months(r, r.sets[0].epe); };
    auto ene = [](const GenericResult& r) { return at_months(r, r.sets[0].ene); };
    auto pfe = [](const GenericResult& r) { return r.sets[0].pfe; };
    o.epe_before = curve(rb, epe), o.epe_after = curve(ra, epe);
    o.ene_before = curve(rb, ene), o.ene_after = curve(ra, ene);
    if (cfg.pfe) o.pfe_before = curve(rb, pfe), o.pfe_after = curve(ra, pfe);

    const GenericConfig plain = plain_config(cfg);
    GenericConfig with_pfe = plain;
    with_pfe.pfe = cfg.pfe && !market.pfe;
    const GenericEngine alone = set_engine(market, market.market, only.rating, only.set, with_pfe);
    o.alone = o.after, o.pfe_alone = o.pfe_after;
    if (existing) {
        lap();
        const GenericResult r = alone.run();
        o.alone = vas(r);
        o.timing.va += lap();
        if (with_pfe.pfe) o.pfe_alone = curve(&r, pfe);
        else if (cfg.pfe) o.pfe_alone = pfe_profile(market, only, cfg), o.pfe_alone.resize(o.t.size(), 0.0);
        o.timing.pfe += lap();
    }
    o.mtm_new = alone.dump_path(0).mtm[0];

    const auto& f = market.market.curves[market.market.curve(market.market.numeraire)].f0;
    for (const auto& q : trades) {
        double d = 1.0, annuity = 0.0;
        const int days = static_cast<int>(std::lround(q.maturity * kDaysPerYear));
        std::size_t next = 0;
        double N = q.balance.empty() ? std::fabs(q.notional) : 0.0;
        for (int k = 0; k < days; ++k) {
            for (; next < q.balance.size() && q.balance[next].first <= k; ++next) N = q.balance[next].second;
            d *= std::exp(-f[std::min<std::size_t>(static_cast<std::size_t>(k / kDaysPerBucket), f.size() - 1)] / kDaysPerYear);
            annuity += N * d / kDaysPerYear;
        }
        o.bp_value += 1e-4 * annuity;
    }

    const Stress z = stress_scenarios(market, set, with, a.r, b ? &b->r : nullptr, shocks, plain);
    o.scenarios = z.scenarios, o.jumps_before = z.before, o.jumps_after = z.after;
    o.timing.stress = z.seconds, o.timing.stress_runs = z.runs;
    o.timing.split = z.full > 0.0;
    o.timing.sweep = swept;
    const double values = o.timing.split ? std::min(swept, z.full) : swept;
    o.timing.va += values, o.timing.greeks += swept - values;
    return o;
}

// Taxa ou strike que zera o MtM: `make` monta o trade em função dela. Newton-secante, sem simular.
template <class Make>
double par_level(const GenericMarket& m, Make&& make, double guess, const GenericConfig& base) {
    GenericConfig cfg = base;
    cfg.n_paths = 2, cfg.pfe = false, cfg.stable_draws = cfg.event_nodes = true;
    auto value = [&](double x) {
        GenericNettingSet s;
        s.id = "par";
        s.trades = {make(x)};
        return GenericEngine(m, {s}, {}, cfg).dump_path(0).mtm[0];
    };
    double x0 = guess, x1 = guess * 1.01, v0 = value(x0), v1 = value(x1);
    for (int i = 0; i < 20 && v1 != v0 && std::fabs(x1 - x0) > 1e-13 * std::fabs(x1); ++i) {
        const double x = x1 - v1 * (x1 - x0) / (v1 - v0);
        x0 = x1, v0 = v1, x1 = x, v1 = value(x);
    }
    return x1;
}

// Curva de hazard a partir de spreads zero de crédito (ex.: curvas da ANBIMA), nas faixas de `like`:
//  exp(-s(T) T) = 1 - LGD PD(T)  ~  exp(-LGD H(T)), logo H(T) = s(T) T / LGD.
//  O spread de debênture inclui prêmio de liquidez, então a PD sai conservadora (alta).
inline StepCurve hazard_from_spreads(const std::vector<double>& tenors, const std::vector<double>& spreads, double lgd,
                                     const StepCurve& like) {
    if (tenors.empty() || tenors.size() != spreads.size()) throw std::invalid_argument("curva de credito vazia");
    auto s = [&](double t) {
        if (t <= tenors.front()) return spreads.front();
        for (std::size_t i = 1; i < tenors.size(); ++i)
            if (t <= tenors[i]) return spreads[i - 1] + (spreads[i] - spreads[i - 1]) * (t - tenors[i - 1]) / (tenors[i] - tenors[i - 1]);
        return spreads.back();
    };
    StepCurve h{like.edges, {}};
    double a = 0.0;
    for (std::size_t b = 0; b <= h.edges.size(); ++b) {
        const double e = b < h.edges.size() ? h.edges[b] : std::max(a + 1.0, tenors.back());
        h.values.push_back(std::max((s(e) * e - (a > 0.0 ? s(a) * a : 0.0)) / (lgd * (e - a)), 0.0));
        a = e;
    }
    return h;
}

}  // namespace qf::xa::gmc
