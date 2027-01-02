// Calculadora de cotação chamada pelo servidor tools/xva_quotes.py (também roda sozinha).
//
//   demo_quote --universe out/universo.json                       carteiras, netting sets e ratings do dia
//   demo_quote --request req.csv --set C1-NS2 --out quote.json    trades novos num netting set existente
//   demo_quote --request req.csv --new-rating A --out quote.json  cliente novo (--csa none|mta|termos: ver read_csa)
//
//  req.csv: product,side,notional,maturity_days,level,tenor,average_days,reference,joint,recovery,fx_jump,pair,fixed_fx,level2,barrier,monitoring
//    product  pre_cdi | real_cdi | usd_cdi | sofr_cdi | ndf_usd | call_eq | put_eq
//             call_usd | put_usd: europeia de cambio | collar_usd: compra a call de level2 e vende a put de level (lado +1)
//             call_spread_usd | put_spread_usd: entre level e level2 | digital_call_usd | digital_put_usd: o notional e o valor pago
//             lookback_call_usd (maximo - strike) | lookback_put_usd (strike - minimo) | ..._float: cambio final - minimo, maximo - cambio final
//             american_call_usd | american_put_usd: exercicio em qualquer dia
//             call_out_usd | put_out_usd | call_in_usd | put_in_usd: knock-out e knock-in
//             ndf_usd_asian | call_usd_asian | put_usd_asian: sobre a media do cambio
//             ..._asian_float: strike flutuante, cambio final contra a media (level vazio)
//             cap_cdi | floor_cdi: sobre o CDI acumulado de cada periodo | cap_sofr | floor_sofr: SOFR 1D ou Term
//             swap: duas pernas com cronograma, lidas em ordem de --swaps ARQ.txt (formato em swap.hpp)
//    side     1: recebemos a perna fixa / compramos;  -1: o contrário
//    tenor    so em sofr_cdi: 1D (SOFR diario, padrao) | 1M | 3M | 6M | 12M (Term SOFR)
//             em cap_cdi e floor_cdi, de quanto em quanto tempo paga: 1M | 3M | 6M (padrao) | 12M | end (so no vencimento)
//             em cap_sofr e floor_sofr, como em sofr_cdi, com 3M de padrao; o 1D paga a cada trimestre
//    average_days  so nos asiaticos: dias uteis da media (padrao 21), que termina 2 dias antes do pagamento
//    reference     extinguisher: client (o proprio cliente) ou o rating de um terceiro; vazio: nao extingue
//    joint         do terceiro: parte dos defaults do cliente que o derrubam junto, de 0 a 1 (padrao 0)
//    recovery      fracao do valor do trade paga na extincao, de 0 a 1 (padrao 0)
//    fx_jump       salto do dolar no default do terceiro (0.2 = +20%)
//    pair          moeda de usd_cdi, ndf_usd*, call_usd*, put_usd* e da perna usd do swap (ex.: MXNBRL). Vazio: USDBRL
//    level    taxa, strike ou, em sofr_cdi, spread sobre a SOFR; vazio: a que zera o MtM (opção: o preço à vista; cap e floor: o strike em que os dois valem o mesmo)
//    monitoring  tambem na lookback: que cambios contam para o maximo ou minimo
//    level2   segundo strike, maior que level: collar e spreads. No collar, um dos dois pode vir vazio: o de custo zero
//    barrier  nivel da barreira. Acima do cambio de hoje e de alta; abaixo, de baixa
//    monitoring  da barreira: continuous (qualquer negocio, padrao) | daily (so o fixing de cada dia)
//  --client-fx-jump PCT: salto do dolar no default do cliente. Vale para o netting set inteiro.
//  --market ARQ.txt: curvas de verdade (tools/mercado_b3.py). As carteiras continuam sinteticas.
//  Ajustes do trader: --rating R  --rates-bp X  --fx-pct X  --vol-pct X  --funding-bp X  --default-fx-pct X (no lugar de --client-fx-jump)
//  --market-pfe ARQ.txt: mesmas curvas e precos de hoje, com as vols do PFE (historicas). Sem ele, o PFE usa as vols de --market.
//  --currencies ARQ.csv: moedas sem curva propria (currency.hpp), somadas aos dois mercados
//  --smile ARQ.csv: vol por delta ou strike (smile.hpp). Cada opcao e aprecada com a vol do strike dela.
//  --commodities ARQ.csv: commodities em dolar (commodity.hpp). Produtos: ndf_, call_ e put_ + cmd (strike em R$), cmdus (strike em US$) ou cmdq
//    (quanto; `fixed_fx` = R$ por US$ do contrato, padrao o dolar de hoje); + _asian para a media, e + _last se ela e convertida pela PTAX final.
//    `pair` = BRENTBRL; o notional e em R$, ao preco de hoje
//  --cds ARQ.csv: referencias de CDS (cds.hpp). Produto `cds`: `pair` = a referencia, `level` = spread, `joint` = chance de ela quebrar junto com o cliente; lado +1 compra protecao
//  --mpor N: MPOR em dias uteis para todos os CSAs, no lugar do de cada um. 0: o colateral de cada chamada ja e o do dia
//  --pfe-quantile Q: percentil do PFE (padrao 0.95)
//  --pfe-fx-drift carry|zero: cambio do PFE anda pelo diferencial de juros (padrao) ou fica parado em media
//    --rates-vol pca|hw1|hw2|hw3: vol das curvas; hwJ = Hull-White de J fatores ajustado a PCA (hull_white_vol.hpp)
//  --credit-curves ARQ.csv (rating,tenor,spread_bp): ver tools/anbima_curvas.py
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "json_export.hpp"
#include "qf/xasset/barrier_smile.hpp"
#include "qf/xasset/cds.hpp"
#include "qf/xasset/commodity.hpp"
#include "qf/xasset/currency.hpp"
#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/hjm_calibration.hpp"
#include "qf/xasset/hull_white_vol.hpp"
#include "qf/xasset/quote.hpp"
#include "qf/xasset/swap.hpp"

using namespace qf::xa::gmc;

static std::vector<std::vector<std::string>> read_csv(const std::string& path, std::vector<std::size_t> columns) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error("nao abri " + path);
    std::vector<std::vector<std::string>> out;
    std::string line;
    std::getline(f, line);  // cabeçalho
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> c(1);
        for (char ch : line) {
            if (ch == ',') c.emplace_back(); else c.back() += ch;
        }
        if (std::find(columns.begin(), columns.end(), c.size()) == columns.end()) throw std::invalid_argument(path + ": linha com numero errado de colunas");
        c.resize(columns.back());  // pedidos gravados antes da coluna existir
        out.push_back(std::move(c));
    }
    return out;
}
static double number(const std::string& s) {
    std::size_t used = 0;
    const double v = std::stod(s, &used);
    if (used != s.size() || !std::isfinite(v)) throw std::invalid_argument("numero invalido: " + s);
    return v;
}

// ---- moedas ----
static std::string currency(const std::string& pair) { return pair.substr(0, pair.size() - 3); }  // MXNBRL -> MXN
static bool is_fx(const GenericMarket& m, const ScalarRiskFactors& x) { return x.drift.rate_differential && x.name != "IPCA" && !m.commodities.count(x.name); }
static const ScalarRiskFactors& fx_pair(const GenericMarket& m, const std::string& pair) {
    for (const auto& x : m.scalars)
        if (x.name == pair && is_fx(m, x)) return x;
    throw std::invalid_argument("o par " + pair + " nao esta no mercado de hoje");
}

// "IPCA + x CDI": o que recebemos primeiro
static std::string swap_name(const SwapText& w) {
    auto leg = [&](const SwapLeg& l) -> std::string {
        char b[32];
        switch (l.kind) {
            case LegKind::Pre: return "Pré";
            case LegKind::Ipca: return "IPCA+";
            case LegKind::IpcaReset: return "IPCA+ reset";
            case LegKind::Usd: return currency(w.pair);
            case LegKind::Sofr: return l.tenor == "1D" ? "SOFR 1D" : "Term SOFR " + l.tenor;
            default: break;
        }
        if (l.leverage == 1.0) return "CDI";
        std::snprintf(b, sizeof b, "%g%% CDI", 100.0 * l.leverage);
        return b;
    };
    const bool first = w.legs[0].notional > 0.0;
    return leg(w.legs[first ? 0 : 1]) + " x " + leg(w.legs[first ? 1 : 0]);
}

// O que extingue o trade. Para achar o nível ao par só importa a hazard da referência: `par` leva a do cliente no lugar dele.
static std::optional<Extinguisher> read_extinguisher(const std::vector<std::string>& c, const Snapshot& s, const RatedSet& set, bool par) {
    const std::string& client = set.rating;
    if (c[7].empty()) {
        if (!c[8].empty() || !c[9].empty() || !c[10].empty()) throw std::invalid_argument("joint, recovery e fx_jump pedem reference");
        return std::nullopt;
    }
    Extinguisher x;
    x.recovery = c[9].empty() ? 0.0 : number(c[9]);
    const bool own = c[7] == "client";
    if (own && (!c[8].empty() || !c[10].empty())) throw std::invalid_argument("joint e fx_jump so valem para um terceiro");
    if (own && !par) return x;
    x.rating = own ? client : c[7];
    if (!s.hazard.count(x.rating)) throw std::invalid_argument("extinguisher: rating sem curva: " + x.rating);
    x.joint = c[8].empty() ? 0.0 : number(c[8]);
    x.name = "terceiro " + x.rating + "/" + c[8] + "/" + c[10];  // trades com o mesmo terceiro acabam juntos
    x.hazard = s.hazard.at(x.rating);
    if (own) x.fx_jump = set.set.fx_jump;
    else if (!c[10].empty()) x.fx_jump = {"USDBRL", number(c[10])};
    return x;
}
static GenericTrade extinguished(GenericTrade t, const std::optional<Extinguisher>& x) {
    t.extinguisher = x;
    return t;
}

static QuoteTrade make_swap(SwapText w, std::size_t k, const GenericMarket& m, const GenericConfig& cfg, double& level, const std::optional<Extinguisher>& ext) {
    w.id = "NOVO" + std::to_string(k + 1);
    if (w.legs[0].notional * w.legs[1].notional >= 0.0) throw std::invalid_argument(w.id + ": uma perna ativa e uma passiva");
    const auto& ccy = fx_pair(m, w.pair);
    const double fx = ccy.S0;
    const SwapLeg& l = w.legs[0];
    const double unit = l.kind == LegKind::Usd || l.kind == LegKind::Sofr ? fx : 1.0;
    if (w.par) {
        const LegKind c = w.legs[*w.par].kind;
        const double guess = c == LegKind::Pre ? 0.13 : c == LegKind::Usd ? zero_rate(m, ccy.drift.foreign, w.maturity()) : c == LegKind::Cdi || c == LegKind::Sofr ? 0.005 : 0.07;
        level = par_level(m, [&](double r) { return extinguished(w.trade(r), ext); }, guess, cfg);
    }
    QuoteTrade q{w.trade(level), swap_name(w), std::fabs(l.notional) * unit, w.maturity(), {}};
    double N = q.notional;
    q.balance.push_back({std::max(0, static_cast<int>(std::lround(l.start * kDaysPerYear))), N});
    for (std::size_t j = 0; j < l.pay.size(); ++j)
        q.balance.push_back({static_cast<int>(std::lround(l.pay[j] * kDaysPerYear)), N -= l.amort[j] * unit});
    return q;
}

static bool is_commodity(const std::string& p) { return p.find("_cmd") != std::string::npos; }
static QuoteTrade make_commodity(const std::vector<std::string>& c, std::size_t k, const GenericMarket& m, const GenericConfig& cfg, double& level, const std::optional<Extinguisher>& ext) {
    const std::string id = "NOVO" + std::to_string(k + 1), &p = c[0], &pair = c[11], who = "trade " + std::to_string(k + 1);
    const double side = number(c[1]), N = number(c[2]), days = number(c[3]), T = days / kDaysPerYear;
    if ((side != 1.0 && side != -1.0) || !(N > 0.0) || days != std::floor(days) || days < 5.0 || T > 6.0) throw std::invalid_argument(who + ": lado +1/-1, notional > 0, prazo de 5 dias uteis a 6 anos");
    if (!m.commodities.count(pair)) throw std::invalid_argument(who + ": a commodity " + pair + " nao esta no mercado de hoje");
    // (ndf|call|put)_cmd: strike em R$ (composite); _cmdus: em US$; _cmdq: quanto. _asian: media; _last: convertida pela PTAX final
    static const std::set<std::string> known{"ndf_cmd", "ndf_cmdus", "ndf_cmdq", "ndf_cmd_asian", "ndf_cmdus_asian", "ndf_cmdq_asian", "ndf_cmd_asian_last", "ndf_cmdus_asian_last",
        "call_cmd", "call_cmdus", "call_cmdq", "call_cmd_asian", "call_cmdus_asian", "call_cmdq_asian", "call_cmd_asian_last", "call_cmdus_asian_last", "put_cmd", "put_cmdus", "put_cmdq", "put_cmd_asian", "put_cmdus_asian", "put_cmdq_asian", "put_cmd_asian_last", "put_cmdus_asian_last"};
    if (!known.count(p)) throw std::invalid_argument("produto desconhecido: " + p);
    auto has = [&](const char* x) { return p.find(x) != std::string::npos; };
    const bool asian = has("_asian"), option = p[0] != 'n';
    CommodityDeal d;
    d.pair = pair, d.pay = !option ? CommodityPay::Forward : p[0] == 'c' ? CommodityPay::Call : CommodityPay::Put;
    d.fx = has("_cmdus") ? CommodityFx::Dollar : has("_cmdq") ? CommodityFx::Quanto : CommodityFx::Composite, d.final_ptax = has("_last");
    const bool brl = d.fx == CommodityFx::Composite, quanto = d.fx == CommodityFx::Quanto;
    if (!asian && !c[6].empty()) throw std::invalid_argument(who + ": dias da media so em produto asiatico");
    const double n = !asian ? 0.0 : c[6].empty() ? 21.0 : number(c[6]), end = T - 2.0 / kDaysPerYear, S0 = m.scalars[m.scalar(pair)].S0, X0 = fx_pair(m, "USDBRL").S0;
    if (asian && (n != std::floor(n) || n < 1.0 || n > days - 2.0)) throw std::invalid_argument(who + ": media de 1 dia ate o prazo menos 2");
    if (!quanto && !c[12].empty()) throw std::invalid_argument(who + ": cambio fixo so no quanto");
    if (quanto && !((d.fixed_fx = c[12].empty() ? X0 : number(c[12])) > 0.0)) throw std::invalid_argument(who + ": cambio fixo invalido");
    d.T_pay = T, d.t_fix = option ? T : end, d.quantity = side * N / S0;
    if (asian) d.average = daily_average(end, static_cast<int>(n));
    auto make = [&](double K) { d.K = K; return commodity_trade(id, d); };
    const double guess = brl ? S0 * std::exp((zero_rate(m, "DI", end) - zero_rate(m, m.scalars[m.scalar(pair)].drift.foreign, end)) * end) : quanto ? quanto_future(m, pair, end) : future_usd(m, pair, end);
    level = !c[4].empty() ? number(c[4]) : option ? (brl ? S0 : S0 / X0) : par_level(m, [&](double x) { return extinguished(make(x), ext); }, guess, cfg);
    if (!(level > 0.0)) throw std::invalid_argument(who + ": strike invalido");
    char fixed[32];
    std::snprintf(fixed, sizeof fixed, "%.4f", d.fixed_fx);
    for (char* q = fixed; *q; ++q) if (*q == '.') *q = ',';
    const std::string name = std::string(!option ? asian ? "NDF asiático" : "Termo" : d.pay == CommodityPay::Call ? "Call" : "Put") + (option && asian ? " asiática" : "") + (quanto ? " quanto de " : " de ") + m.commodities.at(pair).name +
                             (brl ? ", strike em R$" : ", strike em US$") + (quanto ? std::string(", câmbio fixo ") + fixed : "") + (asian ? ", média de " + std::to_string(static_cast<int>(n)) + (n == 1.0 ? " dia" : " dias") : "") + (d.final_ptax ? ", PTAX final" : "");
    return {make(level), name, N, T, {}};
}

static QuoteTrade make_cds(const std::vector<std::string>& c, std::size_t k, const GenericMarket& m, double& level) {
    const std::string id = "NOVO" + std::to_string(k + 1), &ref = c[11], who = "trade " + std::to_string(k + 1);
    const double side = number(c[1]), N = number(c[2]), days = number(c[3]), joint = c[8].empty() ? 0.0 : number(c[8]);
    if ((side != 1.0 && side != -1.0) || !(N > 0.0) || days != std::floor(days) || days < 5.0 || days > 1512.0) throw std::invalid_argument(who + ": lado +1/-1, notional > 0, prazo de 5 dias uteis a 6 anos");
    if (!m.credits.count(ref)) throw std::invalid_argument(who + ": a referencia " + ref + " nao esta no mercado de hoje");
    if (!c[7].empty() || !c[9].empty() || !c[10].empty()) throw std::invalid_argument(who + ": CDS nao combina com extinguisher");
    const CreditInfo& i = m.credits.at(ref);
    const int T = static_cast<int>(days);
    level = c[4].empty() ? cds_legs(m, ref, T).par() : number(c[4]);
    if (!(level > 0.0 && level < 1.0)) throw std::invalid_argument(who + ": spread entre 0 e 10000 bp");
    const double fx = i.pair.empty() ? 1.0 : fx_pair(m, i.pair).S0;
    return {cds_on(id, m, ref, side * N / fx, level, T, joint), "CDS de " + ref + (i.pair.empty() ? ", em R$" : ", em " + currency(i.pair)), N, days / kDaysPerYear, {}};
}

// Europeia, collar, spread e digital de câmbio. O fixing é 2 dias antes do pagamento, como no NDF
static const std::map<std::string, const char*> kFxOptions{{"call_usd", "Call USD"}, {"put_usd", "Put USD"}, {"collar_usd", "Collar USD"}, {"call_spread_usd", "Call spread USD"},
    {"put_spread_usd", "Put spread USD"}, {"digital_call_usd", "Digital USD, paga se subir"}, {"digital_put_usd", "Digital USD, paga se cair"},
    {"call_out_usd", "Call knock-out USD"}, {"put_out_usd", "Put knock-out USD"}, {"call_in_usd", "Call knock-in USD"}, {"put_in_usd", "Put knock-in USD"},
    {"lookback_call_usd", "Call lookback USD"}, {"lookback_put_usd", "Put lookback USD"}, {"lookback_call_usd_float", "Call lookback USD, strike = mínimo"}, {"lookback_put_usd_float", "Put lookback USD, strike = máximo"},
    {"american_call_usd", "Call americana USD"}, {"american_put_usd", "Put americana USD"}};
static QuoteTrade make_fx_option(const std::vector<std::string>& c, std::size_t k, const GenericMarket& m, const GenericConfig& cfg, double& level, double& level2, const std::optional<Extinguisher>& ext) {
    const std::string id = "NOVO" + std::to_string(k + 1), &p = c[0], pair = c[11].empty() ? "USDBRL" : c[11], who = "trade " + std::to_string(k + 1);
    const double side = number(c[1]), N = number(c[2]), days = number(c[3]), T = days / kDaysPerYear, fix = T - 2.0 / kDaysPerYear;
    if ((side != 1.0 && side != -1.0) || !(N > 0.0) || days != std::floor(days) || days < 5.0 || T > 6.0) throw std::invalid_argument(who + ": lado +1/-1, notional > 0, prazo de 5 dias uteis a 6 anos");
    const auto& ccy = fx_pair(m, pair);
    const double fx = ccy.S0, q = side * N / fx;
    const bool collar = p == "collar_usd", spread = p.find("_spread_") != std::string::npos, digital = p.compare(0, 8, "digital_") == 0, call = p.compare(digital ? 8 : 0, 4, "call") == 0;
    level = c[4].empty() ? 0.0 : number(c[4]), level2 = c[13].empty() ? 0.0 : number(c[13]);
    if (level < 0.0 || level2 < 0.0 || (!c[4].empty() && level == 0.0) || (!c[13].empty() && level2 == 0.0)) throw std::invalid_argument(who + ": strike invalido");
    if (!collar && !spread && level2 != 0.0) throw std::invalid_argument(who + ": segundo strike so em collar e spread");
    if (spread && level2 == 0.0) throw std::invalid_argument(who + ": o spread pede o segundo strike");
    if (collar) {
        if (level == 0.0 && level2 == 0.0) throw std::invalid_argument(who + ": o collar pede pelo menos um strike");
        const double F = fx * std::exp((zero_rate(m, "DI", fix) - zero_rate(m, ccy.drift.foreign, fix)) * fix);
        // custo zero: o strike que falta fica do outro lado do forward
        if (level2 == 0.0) {
            if (level >= F) throw std::invalid_argument(who + ": custo zero: o strike da put precisa ficar abaixo do dolar a termo");
            level2 = par_level(m, [&](double x) { return extinguished(collar_on(id, "DI", pair, level, x, fix, T, q), ext); }, F * F / level, cfg);
        } else if (level == 0.0) {
            if (level2 <= F) throw std::invalid_argument(who + ": custo zero: o strike da call precisa ficar acima do dolar a termo");
            level = par_level(m, [&](double x) { return extinguished(collar_on(id, "DI", pair, x, level2, fix, T, q), ext); }, F * F / level2, cfg);
        }
    } else if (level == 0.0) level = fx;
    if (!std::isfinite(level) || !std::isfinite(level2) || !(level > 0.0) || ((collar || spread) && !(level2 > level))) throw std::invalid_argument(who + ": o segundo strike precisa ser maior que o primeiro");
    std::string name = kFxOptions.at(p);
    name.replace(name.find("USD"), 3, currency(pair));
    if (p.compare(0, 9, "american_") == 0) return {american_on(id, "DI", pair, level, fix, T, q, p.compare(9, 4, "call") == 0), name, N, T, {}};
    if (p.compare(0, 9, "lookback_") == 0) {
        const bool floating = p.size() > 6 && p.substr(p.size() - 6) == "_float";
        if (floating && !c[4].empty()) throw std::invalid_argument(who + ": strike flutuante: o strike e o maximo ou o minimo, deixe-o vazio");
        if (!c[15].empty() && c[15] != "daily" && c[15] != "continuous") throw std::invalid_argument(who + ": observacao da lookback: continuous ou daily");
        const std::optional<double> K = floating ? std::nullopt : std::optional<double>(level);
        if (floating) level = 0.0;
        return {lookback_on(id, "DI", pair, K, c[15] == "daily", fix, T, q, p.compare(9, 4, "call") == 0), name, N, T, {}};
    }
    if (const bool in = p.find("_in_") != std::string::npos; in || p.find("_out_") != std::string::npos) {
        if (c[14].empty()) throw std::invalid_argument(who + ": informe o nivel da barreira");
        const double H = number(c[14]);
        if (!(H > 0.0) || H == fx) throw std::invalid_argument(who + ": barreira > 0 e diferente do cambio de hoje");
        if (!c[15].empty() && c[15] != "daily" && c[15] != "continuous") throw std::invalid_argument(who + ": monitoramento da barreira: continuous ou daily");
        if (!in && (H > fx) == call && (call ? H <= level : H >= level)) throw std::invalid_argument(who + ": este knock-out nunca paga: para chegar ao strike, o cambio passa pela barreira");
        return {barrier_on(id, "DI", pair, level, H, fx, in, c[15] == "daily", fix, T, q, call), name, N, T, {}};
    }
    return {collar ? collar_on(id, "DI", pair, level, level2, fix, T, q) : spread ? spread_on(id, "DI", pair, level, level2, fix, T, q, call)
            : digital ? digital_on(id, "DI", pair, level, fix, T, side * N, call) : european_on(id, "DI", pair, level, fix, T, q, call), name, N, T, {}};
}

// Vol média do ativo até T, sem a dos juros: a que a lookback usa
static double spot_only_vol(const ScalarRiskFactors& x, double T) {
    double v = 0.0, a = 0.0;
    for (std::size_t b = 0; b < x.vol_steps() && a < T; ++b) {
        const double e = b < x.vol_shape.edges.size() ? std::min(x.vol_shape.edges[b], T) : T;
        v += x.sigma(b) * x.sigma(b) * (e - a), a = e;
    }
    return std::sqrt(v / T);
}

// Barreira e lookback com e sem o tratamento do smile. Em R$, pelo notional do trade; a extinção não entra
static barrier::SmilePrice path_prices(const GenericMarket& m, const GenericFlow& f) {
    const auto& x = m.scalars[m.scalar(f.scalar)];
    const double T = f.t_fix.value_or(f.t_pay), a = f.lookback ? spot_only_vol(x, T) : T >= 1.0 / 12 ? model_spot_vol(m, m.scalar(f.scalar), T) : x.sigma(0);
    const auto s = m.smiles.find(f.scalar);
    const double F = x.S0 * std::exp((zero_rate(m, x.drift.dom, T) - zero_rate(m, x.drift.foreign, T)) * T);
    auto vol = [&](double K) { return s == m.smiles.end() ? a : a * s->second.ratio(K, T); };
    barrier::SmilePrice p;
    if (f.lookback) p = barrier::lookback_smile_price(x.S0, F, T, f.strike, f.call, f.lookback->daily ? x.sigma(0) : 0.0, a, vol);
    else p = barrier::smile_price({x.S0, F, T, f.strike, f.barrier->level, f.call ? 1.0 : -1.0, f.barrier->up, f.barrier->in, f.barrier->daily ? x.sigma(0) : 0.0}, a, vol);
    const double k = f.amount * std::exp(-zero_rate(m, f.curve, f.t_pay) * f.t_pay);
    p.one_vol *= k, p.smile *= k, p.european *= k;
    return p;
}

// A americana contra a europeia, em R$, pelo notional do trade, sem a extinção. exercise: câmbio a partir do qual vale exercer
// hoje (0: não vale em nível nenhum)
struct AmericanView {
    double european = 0.0, price = 0.0, exercise = 0.0;
    bool now = false;
};
static AmericanView american_view(const GenericMarket& m, const GenericFlow& f) {
    const std::size_t x = m.scalar(f.scalar);
    const auto& s = m.scalars[x];
    const double T = f.t_fix.value_or(f.t_pay), w = f.call ? 1.0 : -1.0, a = spot_only_vol(s, T), b = T >= 1.0 / 12 ? model_spot_vol(m, x, T) : s.sigma(0);
    const auto smile = m.smiles.find(f.scalar);
    const double scale = smile == m.smiles.end() ? 1.0 : smile->second.ratio(f.strike, T), v = a * a * T * scale * scale, vf = b * b * T * scale * scale;
    const double R = zero_rate(m, s.drift.dom, T) * T, g = R - zero_rate(m, s.drift.foreign, T) * T, sd = std::sqrt(vf), d = (std::log(s.S0 / f.strike) + g) / sd + 0.5 * sd;
    const double k = f.amount * std::exp(-zero_rate(m, f.curve, f.t_pay) * f.t_pay);
    AmericanView o;
    o.european = k * w * (s.S0 * std::exp(g) * aad::normal_cdf(w * d) - f.strike * aad::normal_cdf(w * (d - sd)));
    o.price = k * std::exp(R) * american::value<double>(std::log(s.S0), std::log(s.S0) + g, -R, v, vf, f.strike, w);
    if (american::early(R, g, w)) o.exercise = std::exp(american::boundary(g, std::exp(-R), v, f.strike, w)), o.now = w * (s.S0 - o.exercise) >= 0.0;
    return o;
}

static QuoteTrade make_trade(const std::vector<std::string>& c, std::size_t k, const GenericMarket& m, const GenericConfig& cfg, double& level, const std::optional<Extinguisher>& ext) {
    const std::string id = "NOVO" + std::to_string(k + 1), &p = c[0];
    const double side = number(c[1]), N = number(c[2]), days = number(c[3]), T = days / kDaysPerYear;
    if ((side != 1.0 && side != -1.0) || !(N > 0.0) || days != std::floor(days) || days < 5.0 || T > 6.0)
        throw std::invalid_argument("trade " + std::to_string(k + 1) + ": lado +1/-1, notional > 0, prazo de 5 dias uteis a 6 anos");
    const bool rec = side > 0.0;
    const bool in_currency = p == "usd_cdi" || p.find("_usd") != std::string::npos;
    if (!in_currency && !c[11].empty() && !(p == "sofr_cdi" && c[11] == "USDBRL")) throw std::invalid_argument("trade " + std::to_string(k + 1) + ": " + p + " nao aceita outra moeda");
    const std::string pair = c[11].empty() ? "USDBRL" : c[11];
    const auto& ccy = fx_pair(m, pair);
    const double fx = ccy.S0, eq = m.scalars[m.scalar("EQ1")].S0;
    // primeira perna curta: o CDI começa a acumular hoje, e o cupom é proporcional
    auto start_today = [&](GenericTrade t, double rate, const std::string& kind) {
        const double first = t.cdi[0].pay_dates.front();
        t.cdi[0].accrued = 1.0;
        for (auto& f : t.flows)
            if (std::fabs(f.t_pay - first) < 1e-9) {
                const double unit = kind == "usd_cdi" ? N / fx : N, last = t.flows.size() == 1 ? 1.0 : 0.0;
                const double cpn = kind == "usd_cdi" ? rate * first : std::pow(1.0 + rate, first) - 1.0;
                f.amount = side * unit * (cpn + last);
            }
        return t;
    };
    std::function<GenericTrade(double)> make;
    double guess = 0.14;
    const double foreign = zero_rate(m, ccy.drift.foreign, T), forward = fx * std::exp((zero_rate(m, "DI", T) - foreign) * T);
    auto named = [&](std::string s) { return in_currency ? s.replace(s.find("USD"), 3, currency(pair)) : s; };
    std::string name;
    if (p == "pre_cdi") name = "Pré x CDI", make = [&](double r) { return start_today(fixed_vs_cdi(id, "DI", r, T, N, rec), r, p); };
    else if (p == "real_cdi") name = "Real x CDI", make = [&](double r) { return start_today(fixed_vs_cdi(id, "NTNB", r, T, N, rec), r, p); };
    else if (p == "usd_cdi") name = "USD x CDI", guess = foreign, make = [&](double r) { return start_today(foreign_vs_cdi(id, "DI", pair, r, T, N / fx, N, rec), r, p); };
    else if (p == "sofr_cdi") {
        const std::string tenor = c[5].empty() ? "1D" : c[5];
        if (tenor != "1D" && tenor != "1M" && tenor != "3M" && tenor != "6M" && tenor != "12M") throw std::invalid_argument("tenor de SOFR: 1D, 1M, 3M, 6M ou 12M");
        name = tenor == "1D" ? "SOFR 1D x CDI" : "Term SOFR " + tenor + " x CDI";
        guess = 0.002, make = [&, tenor](double s) { return sofr_vs_cdi(id, "SOFR", "USDBRL", tenor, s, T, N / fx, N, rec); };
    }
    else if (p == "ndf_usd") name = "NDF USD", guess = forward, make = [&](double K) { return forward_on(id, "DI", pair, K, T - 2.0 / kDaysPerYear, T, side * N / fx); };
    else if (p == "call_eq" || p == "put_eq") name = p == "call_eq" ? "Call EQ1" : "Put EQ1", make = [&](double K) { return option_on(id, "DI", "EQ1", K, T, side * N / eq, p == "call_eq"); };
    else if (const bool floating = p.size() > 6 && p.substr(p.size() - 6) == "_float"; p == "ndf_usd_asian" || p == "call_usd_asian" || p == "put_usd_asian" ||
             p == "ndf_usd_asian_float" || p == "call_usd_asian_float" || p == "put_usd_asian_float") {
        const double n = c[6].empty() ? 21.0 : number(c[6]);
        if (n != std::floor(n) || n < 1.0 || n > days - 2.0) throw std::invalid_argument("trade " + std::to_string(k + 1) + ": media de 1 dia ate o prazo menos 2");
        const double end = T - 2.0 / kDaysPerYear;
        const auto avg = daily_average(end, static_cast<int>(n));
        name = (p[0] == 'n' ? "NDF USD asiático" : p[0] == 'c' ? "Call USD asiática" : "Put USD asiática") + std::string(floating ? ", strike flutuante" : "") + std::string(", média de ") + std::to_string(static_cast<int>(n)) + (n == 1.0 ? " dia" : " dias");
        if (floating) {  // o strike é a média: não há nível a cotar
            if (!c[4].empty() || n < 2.0) throw std::invalid_argument("trade " + std::to_string(k + 1) + ": strike flutuante nao leva strike, e pede media de 2 dias ou mais");
            level = 0.0;
            return {p[0] == 'n' ? asian_floating_forward_on(id, "DI", pair, end, avg, T, side * N / fx)
                                : asian_floating_option_on(id, "DI", pair, end, avg, T, side * N / fx, p[0] == 'c'), named(name), N, T, {}};
        }
        if (p[0] == 'n') guess = forward, make = [&, avg](double K) { return asian_forward_on(id, "DI", pair, K, avg, T, side * N / fx); };
        else make = [&, avg](double K) { return asian_option_on(id, "DI", pair, K, avg, T, side * N / fx, p[0] == 'c'); };
    }
    else if (p == "cap_cdi" || p == "floor_cdi" || p == "cap_sofr" || p == "floor_sofr") {
        const std::string who = "trade " + std::to_string(k + 1);
        const bool cap = p[0] == 'c', cdi = p.back() == 'i';
        const std::string tenor = !c[5].empty() ? c[5] : cdi ? "6M" : "3M";
        static const std::map<std::string, std::pair<int, const char*>> months{{"1M", {1, "mensal"}}, {"3M", {3, "trimestral"}}, {"6M", {6, "semestral"}}, {"12M", {12, "anual"}}};
        const bool known = months.count(tenor) > 0;
        if (!known && tenor != (cdi ? "end" : "1D")) throw std::invalid_argument(who + (cdi ? ": pagamento 1M, 3M, 6M, 12M ou end" : ": tenor de SOFR: 1D, 1M, 3M, 6M ou 12M"));
        if (!cdi && known && days <= months.at(tenor).first * kDaysPerBucket) throw std::invalid_argument(who + ": cap ou floor de Term SOFR pede prazo maior que o tenor");
        const double period = cdi ? (known ? months.at(tenor).first / 12.0 : T) : 0.25;
        auto option = [&, cdi, tenor, period](RateOption o, double K) {
            return cdi ? cdi_option(id, "DI", o, K, T, side * N, period) : sofr_option(id, "SOFR", "USDBRL", tenor, o, K, T, side * N / fx, period);
        };
        make = [&, option, cap](double K) { return option(cap ? RateOption::Cap : RateOption::Floor, K); };
        name = std::string(cap ? "Cap" : "Floor") + (cdi ? " de CDI, " + std::string(known ? months.at(tenor).second : "um pagamento no fim") : known ? " de Term SOFR " + tenor : " de SOFR 1D, trimestral");
        // no dinheiro: cap - floor = 0
        level = !c[4].empty() ? number(c[4]) : par_level(m, [&](double K) {
            GenericTrade a = option(RateOption::Cap, K), b = option(RateOption::Floor, K);
            b.floats[0].notional *= -1.0, a.floats.push_back(b.floats[0]);
            return a;
        }, cdi ? 0.13 : 0.04, cfg);
        if (!(level > 0.0 && level <= 1.0)) throw std::invalid_argument(who + ": strike de cap ou floor entre 0 e 100% ao ano");
        return {make(level), name, N, T, {}};
    }
    else throw std::invalid_argument("produto desconhecido: " + p);
    level = !c[4].empty() ? number(c[4]) : p == "call_eq" || p == "put_eq" ? eq : p == "call_usd_asian" || p == "put_usd_asian" ? fx : par_level(m, [&](double x) { return extinguished(make(x), ext); }, guess, cfg);
    if (!(level > (p == "usd_cdi" || p == "sofr_cdi" ? -0.5 : 0.0))) throw std::invalid_argument("trade " + std::to_string(k + 1) + ": taxa ou strike invalido");
    return {make(level), named(name), N, T, {}};
}

// Curvas por rating; os ratings que o arquivo não traz seguem a variação do pior que ele traz
static std::vector<std::string> load_credit(Snapshot& s, const std::string& path) {
    std::map<std::string, std::vector<std::pair<double, double>>> in;
    for (const auto& r : read_csv(path, {3})) in[r[0]].push_back({number(r[1]), number(r[2]) * 1e-4});
    const auto scale = rating_scale(s);
    std::string worst;
    StepCurve ref;
    std::vector<std::string> guessed;
    for (const auto& r : scale) {
        const auto it = in.find(r);
        StepCurve& h = s.hazard.at(r);
        if (it != in.end()) {
            std::sort(it->second.begin(), it->second.end());
            std::vector<double> t, v;
            for (const auto& [a, b] : it->second) t.push_back(a), v.push_back(b);
            ref = h, worst = r;
            h = hazard_from_spreads(t, v, 0.6, h);
        } else if (!worst.empty()) {
            const StepCurve& q = s.hazard.at(worst);
            for (std::size_t b = 0; b < h.values.size(); ++b) h.values[b] *= q.values[b] / ref.values[b];
            guessed.push_back(r);
        } else {
            throw std::invalid_argument("curvas de credito: falta o rating " + r);
        }
    }
    return guessed;
}

// Sem o MVA, que seria sempre zero: a margem inicial que o trade novo pediria não está calculada, e a tela diz isso
static void va(json::Writer& w, const char* key, const Vas& v) { w.key(key) = std::vector<double>(v.begin(), v.end() - 1); }

static const char* margin_name(int days) { return days == 1 ? "daily" : days == 5 ? "weekly" : days == 10 ? "biweekly" : days == kDaysPerBucket ? "monthly" : nullptr; }

// none | mta (threshold 0, MTA de 500 mil) | threshold do cliente, nosso, MTA do cliente, nosso (R$), MPOR (dias uteis), reuso (0|1), dias uteis entre chamadas (1|5|10|21).
// Threshold de 1e18: esse lado nao entrega colateral
static std::optional<qf::xa::Csa> read_csa(const std::string& v) {
    if (v == "none") return std::nullopt;
    qf::xa::Csa c;
    c.mta_cpty = c.mta_own = 5e5, c.margin_frequency_days = kDaysPerBucket;
    if (v == "mta") return c;
    std::vector<double> x;
    std::istringstream s(v);
    for (std::string f; std::getline(s, f, ',');) x.push_back(number(f));
    if (x.size() != 7 || !margin_name(static_cast<int>(x[6])) || std::any_of(x.begin(), x.end(), [](double y) { return !(y >= 0.0); }) || x[4] != std::floor(x[4]) || x[4] > 60.0 || (x[0] >= qf::xa::kNeverPosts && x[1] >= qf::xa::kNeverPosts)) throw std::invalid_argument("--csa: none, mta ou sete numeros");
    c.threshold_cpty = x[0], c.threshold_own = x[1], c.mta_cpty = x[2], c.mta_own = x[3];
    c.mpor_days = static_cast<int>(x[4]), c.rehypothecation = x[5] != 0.0, c.margin_frequency_days = static_cast<int>(x[6]);
    return c;
}
static void csa_terms(json::Writer& w, const std::optional<qf::xa::Csa>& c) {
    w.key("csa") = c.has_value();
    if (!c) return;
    w.key("csa_terms");
    auto o = w.object();
    const bool client = c->client_posts(), own = c->we_post();
    w.key("posts") = client && own ? "both" : client ? "client" : "own";
    if (client) w.key("threshold_cpty") = c->threshold_cpty;
    if (own) w.key("threshold_own") = c->threshold_own;
    w.key("mta_cpty") = c->mta_cpty;
    w.key("mta_own") = c->mta_own;
    w.key("mpor_days") = static_cast<double>(c->mpor_days);
    w.key("reuse") = c->rehypothecation;
    w.key("margin") = margin_name(c->margin_frequency_days);
}

static int run(int argc, char** argv) {
    const auto began = std::chrono::steady_clock::now();
    std::string universe, request, out, set_id, new_rating, csa = "none", curves, market, market_pfe, swaps, rates_vol = "pca", fx_drift = "carry", part = "all", currencies, commodities, smile, cds;
    Shock adj;
    int day = 11;
    double client_jump = 0.0;
    std::optional<double> adj_jump, mpor, pfe_quantile;
    std::size_t paths = 5000;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (i + 1 >= argc) throw std::invalid_argument("falta o valor de " + a);
        const std::string v = argv[++i];
        if (a == "--universe") universe = v;
        else if (a == "--request") request = v;
        else if (a == "--out") out = v;
        else if (a == "--set") set_id = v;
        else if (a == "--new-rating") new_rating = v;
        else if (a == "--csa") csa = v;
        else if (a == "--market") market = v;
        else if (a == "--market-pfe") market_pfe = v;
        else if (a == "--currencies") currencies = v;
        else if (a == "--commodities") commodities = v;
        else if (a == "--smile") smile = v;
        else if (a == "--cds") cds = v;
        else if (a == "--pfe-fx-drift") fx_drift = v;
        else if (a == "--swaps") swaps = v;
        else if (a == "--part") part = v;  // main: tudo menos os cenarios. stress: so os cenarios
        else if (a == "--credit-curves") curves = v;
        else if (a == "--day") day = static_cast<int>(number(v));
        else if (a == "--paths") paths = static_cast<std::size_t>(number(v));
        else if (a == "--rating") adj.rating = v;
        else if (a == "--rates-bp") adj.rates_bp = number(v);
        else if (a == "--fx-pct") adj.fx_pct = number(v);
        else if (a == "--vol-pct") adj.vol_pct = number(v);
        else if (a == "--client-fx-jump") client_jump = number(v);
        else if (a == "--default-fx-pct") adj_jump = number(v);
        else if (a == "--rates-vol") rates_vol = v;
        else if (a == "--funding-bp") adj.funding_bp = number(v);
        else if (a == "--mpor") mpor = number(v);
        else if (a == "--pfe-quantile") pfe_quantile = number(v);
        else throw std::invalid_argument("opcao desconhecida: " + a);
    }
    if (mpor && !(*mpor >= 0.0 && *mpor <= 60.0 && *mpor == std::floor(*mpor))) throw std::invalid_argument("--mpor: dias uteis, de 0 a 60");
    if (pfe_quantile && !(*pfe_quantile >= 0.5 && *pfe_quantile < 1.0)) throw std::invalid_argument("--pfe-quantile entre 0.5 e 1");
    if (day < 0 || day > 250) throw std::invalid_argument("--day entre 0 e 250");
    if (adj.fx_pct <= -90.0 || adj.vol_pct <= -90.0) throw std::invalid_argument("choque de cambio ou vol abaixo de -90%");
    if (rates_vol != "pca" && rates_vol != "hw1" && rates_vol != "hw2" && rates_vol != "hw3") throw std::invalid_argument("--rates-vol pca|hw1|hw2|hw3");
    if (fx_drift != "carry" && fx_drift != "zero") throw std::invalid_argument("--pfe-fx-drift carry|zero");
    if (!market_pfe.empty() && market.empty()) throw std::invalid_argument("--market-pfe pede --market");
    const auto new_csa = read_csa(csa);
    sample::DailyBooks world;
    for (int d = 0; d < day; ++d) world.next();
    Snapshot s = world.now();
    const std::size_t M = s.market.curves[s.market.curve("DI")].f0.size();
    GenericMarket hist = simulation_market(s.market, *s.pfe);  // o mercado do PFE, montado com as mesmas pecas
    hist.pricing.reset();
    if (!market.empty()) {
        MarketText real = read_market(market);
        s.date = real.date;
        s.market = merge_market(std::move(real.market), s.market);
        s.pfe.reset();
        if (!market_pfe.empty()) {
            MarketText r = read_market(market_pfe);
            if (r.date != s.date) throw std::invalid_argument("--market-pfe e de " + r.date + ", e --market de " + s.date);
            if (r.market.vol_source == "implicita") throw std::invalid_argument("--market-pfe tem vols implicitas: o PFE pede as historicas");
            s.pfe = real_world(s.market, merge_market(std::move(r.market), hist));
        }
    } else {  // SOFR e DAP = uma curva que já existe + uma diferença inventada. Sem fator próprio, e no fim da lista:
        // não mudam os sorteios nem os outros produtos.
        s.market.curves.push_back(derived_curve("DAP", "DI", std::vector<double>(M, -0.0600)));
        GenericMarket ipca;
        ipca.scalars = {{"IPCA", 1.0, 0.012, RateDifferential("DI", "DAP")}};
        ipca.corr = CorrelationData({"IPCA"}, {1.0});
        s.market = merge_market(std::move(s.market), ipca);
        hist.curves.push_back(derived_curve("DAP", "DI", std::vector<double>(M, -0.0600)));
        hist = merge_market(std::move(hist), ipca);
        s.market.curves.push_back(derived_curve("SOFR", "USD", std::vector<double>(s.market.curves[s.market.curve("USD")].f0.size(), -0.0030)));
        hist.curves.push_back(s.market.curves.back());
        s.pfe = real_world(s.market, hist);
    }
    auto extend = [&](auto&& add) {  // nos dois mercados: o PFE simula com `vol_hist` e as correlações históricas
        const GenericMarket va = add(s.market, false);
        if (s.pfe) {
            GenericMarket h = simulation_market(s.market, *s.pfe);
            h.pricing.reset();
            s.pfe = real_world(va, add(std::move(h), true));
        } else if (s.market.vol_source != "implicita") {  // um mercado só, histórico
            s.pfe = real_world(va, add(s.market, true));
        }
        s.market = va;
    };
    if (!currencies.empty()) extend([&](GenericMarket m, bool h) { return add_currencies(std::move(m), currencies, nullptr, h); });
    if (!commodities.empty()) extend([&](GenericMarket m, bool h) { return add_commodities(std::move(m), commodities, h); });
    if (!cds.empty()) extend([&](GenericMarket m, bool h) { return add_references(std::move(m), cds, h); });
    if (!smile.empty()) s.market = add_smiles(std::move(s.market), read_smiles(smile));  // só no apreçamento: o PFE simula sem ele
    if (fx_drift == "zero") {
        if (!s.pfe) s.pfe = real_world(s.market, s.market);
        s.pfe->zero_fx_drift = true;
    }
    std::vector<std::string> guessed;
    if (!curves.empty()) guessed = load_credit(s, curves);

    if (!universe.empty()) {
        json::Writer w;
        {
            auto o = w.object();
            w.key("date") = s.date;
            w.key("market") = market.empty() ? "sintetico" : "B3";
            w.key("spot") = s.market.scalars[s.market.scalar("USDBRL")].S0;
            w.key("currencies_file") = currencies.empty() ? "" : std::filesystem::path(currencies).filename().string();
            {
                w.key("pairs");
                auto a = w.array();
                for (const auto& x : s.market.scalars) {
                    if (!is_fx(s.market, x)) continue;
                    const auto it = s.market.currency_source.find(x.name);
                    auto p = w.object();
                    w.key("pair") = x.name;
                    w.key("spot") = x.S0;
                    w.key("source") = it == s.market.currency_source.end() ? "curva" : it->second.kind;
                    w.key("last_quote") = it == s.market.currency_source.end() ? 0.0 : it->second.last_quote;
                }
            }
            w.key("smile_file") = smile.empty() ? "" : std::filesystem::path(smile).filename().string();
            w.key("commodities_file") = commodities.empty() ? "" : std::filesystem::path(commodities).filename().string();
            {
                w.key("commodities");
                auto a = w.array();
                for (const auto& [pair, i] : s.market.commodities) {
                    auto p = w.object();
                    w.key("pair") = pair;
                    w.key("name") = i.name;
                    w.key("unit") = i.unit;
                    w.key("spot_usd") = i.spot_usd;
                    w.key("spot") = s.market.scalars[s.market.scalar(pair)].S0;
                    w.key("last_quote") = i.last_quote;
                }
            }
            w.key("cds_file") = cds.empty() ? "" : std::filesystem::path(cds).filename().string();
            {
                w.key("credits");
                auto a = w.array();
                for (const auto& [name, i] : s.market.credits) {
                    auto p = w.object();
                    w.key("name") = name;
                    w.key("currency") = i.pair.empty() ? "R$" : currency(i.pair);
                    w.key("recovery") = i.recovery;
                    w.key("last_quote") = i.last_quote;
                    w.key("quotes");
                    auto q = w.array();
                    for (const auto& [t, x] : i.quotes) w.value(std::vector<double>{t, x});
                }
            }
            w.key("max_days") = (s.market.curves[s.market.curve("DI")].f0.size() - 1) * kDaysPerBucket;
            w.key("ratings") = rating_scale(s);
            w.key("ratings_extrapolated") = guessed;
            w.key("sets");
            auto a = w.array();
            for (const auto& b : s.books)
                for (const auto& n : b.sets) {
                    auto q = w.object();
                    w.key("id") = n.set.id;
                    w.key("book") = b.id;
                    w.key("rating") = n.rating;
                    w.key("trades") = n.set.trades.size();
                    csa_terms(w, n.set.csa);
                }
        }
        w.save(universe);
    }
    if (request.empty()) return 0;
    if (part != "all" && part != "main" && part != "stress") throw std::invalid_argument("--part: all, main ou stress");
    if (out.empty() || set_id.empty() == new_rating.empty()) throw std::invalid_argument("informe --out e um entre --set e --new-rating");

    const auto t0 = std::chrono::steady_clock::now();
    GenericConfig cfg = sample::daily_config(paths);
    if (pfe_quantile) cfg.pfe_quantile = *pfe_quantile;
    cfg.grid = GridKind::FromCsa;  // cada netting set na frequencia do seu CSA
    RatedSet set;
    if (!set_id.empty()) {
        for (const auto& b : s.books)
            for (const auto& n : b.sets)
                if (n.set.id == set_id) set = n;
        if (set.set.id.empty()) throw std::invalid_argument("netting set inexistente: " + set_id);
    } else {
        set.set.id = "CLIENTE_NOVO";
        set.rating = new_rating;
        set.set.csa = new_csa;
    }
    if (mpor) {  // premissa do calculo, no lugar do MPOR de cada CSA
        if (set.set.csa) set.set.csa->mpor_days = static_cast<int>(*mpor);
        for (auto& t : set.set.trades)
            if (t.csa) t.csa->mpor_days = static_cast<int>(*mpor);
    }
    set.set.fx_jump = {"USDBRL", 0.01 * client_jump};
    // O nível ao par é o do mercado de agora, sem os ajustes: o ajuste é da cobrança, não do contrato
    std::vector<QuoteTrade> trades;
    std::vector<double> levels, second;
    const auto rows = read_csv(request, {6, 7, 10, 11, 12, 13, 14, 16});
    const auto legs = swaps.empty() ? std::vector<SwapText>{} : read_swaps(swaps);
    std::size_t next = 0;
    std::vector<std::optional<std::size_t>> solved;
    for (const auto& r : rows) {
        double level = 0.0, level2 = 0.0;
        const bool fx_option = kFxOptions.count(r[0]) > 0;
        if (!fx_option && !r[13].empty()) throw std::invalid_argument("trade " + std::to_string(trades.size() + 1) + ": segundo strike so em collar e spread");
        if ((!r[14].empty() || (!r[15].empty() && r[0].compare(0, 9, "lookback_") != 0)) && r[0].find("_in_usd") == std::string::npos && r[0].find("_out_usd") == std::string::npos) throw std::invalid_argument("trade " + std::to_string(trades.size() + 1) + ": barreira so em knock-in e knock-out");
        solved.emplace_back();
        if (r[0] == "cds") {
            trades.push_back(make_cds(r, trades.size(), s.market, level));
            levels.push_back(level), second.push_back(0.0);
            continue;
        }
        const auto par = read_extinguisher(r, s, set, true);
        auto extinguish = [&] {
            QuoteTrade& t = trades.back();
            t.trade.extinguisher = read_extinguisher(r, s, set, false);
            if (par) t.product += r[7] == "client" ? ", extingue com o cliente" : ", extingue com terceiro " + r[7];
        };
        if (r[0] == "swap") {
            if (next == legs.size()) throw std::invalid_argument("pedido com mais swaps que o arquivo --swaps");
            solved.back() = legs[next].par;
            SwapText w = legs[next++];
            if (!r[11].empty()) w.pair = r[11];
            trades.push_back(make_swap(std::move(w), trades.size(), s.market, cfg, level, par));
            levels.push_back(level), second.push_back(0.0);
            extinguish();
            continue;
        }
        if (fx_option) trades.push_back(make_fx_option(r, trades.size(), s.market, cfg, level, level2, par));
        else trades.push_back((is_commodity(r[0]) ? make_commodity : make_trade)(r, trades.size(), s.market, cfg, level, par));
        levels.push_back(level), second.push_back(level2);
        extinguish();
    }
    const std::string original = set.rating;
    s = shocked(std::move(s), adj);
    if (rates_vol != "pca") {  // ajusta ate o prazo que importa: o maior da carteira, com minimo de 10 anos
        double years = 10.0;
        auto longest = [&](const GenericTrade& t) { for (const auto& f : t.flows) years = std::max(years, f.t_pay); };
        for (const auto& t : set.set.trades) longest(t);
        for (const auto& t : trades) longest(t.trade);
        s.market = hull_white_market(std::move(s.market), static_cast<std::size_t>(rates_vol[2] - '0'), nullptr, years);
    }
    if (!adj.rating.empty()) set.rating = adj.rating;
    if (adj_jump) set.set.fx_jump.size = 0.01 * *adj_jump;
    auto shocks = standard_shocks(s, set.rating);
    if (std::any_of(rows.begin(), rows.end(), [](const auto& r) { return is_commodity(r[0]); }))
        for (double x : {20.0, -20.0}) {
            Shock k;
            k.name = x > 0.0 ? "Commodity em US$ +20%" : "Commodity em US$ -20%", k.commodity_pct = x;
            shocks.push_back(k);
        }
    if (std::any_of(rows.begin(), rows.end(), [](const auto& r) { return is_commodity(r[0]); }))
        for (double x : {0.10, -0.10}) {
            Shock k;
            k.name = x > 0.0 ? "Correlação commodity x dólar +10 pontos" : "Correlação commodity x dólar -10 pontos", k.commodity_corr = x;
            try {  // so se a matriz de correlacoes continuar valida
                const GenericMarket m = shocked(s, k).market;
                std::vector<std::string> all;
                for (const auto& [name, at] : m.corr.index()) all.push_back(name);
                (void)m.corr.cholesky(all);
                shocks.push_back(k);
            } catch (const std::domain_error&) {}
        }
    if (std::any_of(trades.begin(), trades.end(), [](const auto& t) { return t.trade.reference.has_value(); })) {
        double most = 0.0;  // o que o trader mais precisa ver num CDS: quanto do CVA e a referencia quebrar junto com o cliente
        for (const auto& t : trades)
            if (t.trade.reference) most = std::max(most, t.trade.reference->joint);
        Shock wider, none, more;
        wider.name = "Spread das referências +50%", wider.reference_pct = 50.0;
        none.name = "Referência nunca quebra junto com o cliente", none.joint = 0.0;
        more.name = "Quebra conjunta +10 pontos", more.joint = std::min(most + 0.10, 1.0);
        shocks.push_back(wider), shocks.push_back(none), shocks.push_back(more);
    }
    const auto priced_from = std::chrono::steady_clock::now();
    auto scenarios = [](json::Writer& w, const std::vector<ShockResult>& all) {
        w.key("scenarios");
        auto a = w.array();
        for (const auto& x : all) {
            auto r = w.object();
            w.key("name") = x.shock.name;
            w.key("rating") = x.shock.rating;
            va(w, "value", x.incremental);
        }
    };
    auto jumps = [](json::Writer& w, const JumpLadder& before, const JumpLadder& after) {
        w.key("jumps");
        auto o = w.object();
        for (const auto& [name, all] : {std::pair{"before", &before}, std::pair{"after", &after}}) {
            w.key(name);
            auto a = w.array();
            for (const auto& x : all->rows) w.value(std::vector<double>{x.size, x.cva, x.loss, x.official ? 1.0 : 0.0});
        }
    };
    if (part == "stress") {
        const Stress z = price_stress(s, set, trades, cfg, shocks);
        json::Writer w;
        {
            auto o = w.object();
            scenarios(w, z.scenarios), jumps(w, z.before, z.after);
            w.key("timing");
            auto times = w.object();
            w.key("stress") = z.seconds, w.key("stress_runs") = z.runs, w.key("full") = z.full;
        }
        w.save(out);
        return 0;
    }
    if (part == "main") shocks.clear();
    const Quote q = price_quote(s, set, trades, cfg, shocks);

    json::Writer w;
    {
        auto o = w.object();
        w.key("date") = s.date;
        w.key("netting_set") = set.set.id;
        w.key("existing_trades") = set.set.trades.size();
        w.key("rating") = set.rating;
        w.key("rating_original") = original;
        w.key("rating_extrapolated") = std::find(guessed.begin(), guessed.end(), set.rating) != guessed.end();
        csa_terms(w, set.set.csa);
        w.key("n_paths") = paths;
        w.key("pfe_quantile") = cfg.pfe_quantile;
        w.key("rates_vol") = rates_vol;
        {
            w.key("vols");
            auto v = w.object();
            w.key("va") = s.market.vol_source;
            w.key("va_kept") = s.market.vol_kept;
            w.key("pfe") = s.pfe ? s.pfe->vol_source : s.market.vol_source;
            w.key("pfe_fx_drift") = fx_drift;
        }
        w.key("default_fx_pct") = 100.0 * set.set.fx_jump.size;
        {
            w.key("trades");
            auto a = w.array();
            for (std::size_t k = 0; k < trades.size(); ++k) {
                auto t = w.object();
                w.key("product") = trades[k].product;
                w.key("side") = number(rows[k][1]);
                w.key("tenor") = rows[k][5];
                w.key("average_days") = rows[k][6].empty() ? 0.0 : number(rows[k][6]);
                w.key("reference") = rows[k][7];
                w.key("pair") = rows[k][11];
                w.key("fixed_fx") = rows[k][12].empty() ? 0.0 : number(rows[k][12]);
                w.key("notional") = trades[k].notional;
                w.key("maturity") = trades[k].maturity;
                w.key("level") = levels[k];
                w.key("level2") = second[k];
                if (const auto& f0 = trades[k].trade.flows; f0.size() == 1 && (f0[0].barrier || f0[0].lookback)) {
                    if (f0[0].barrier) w.key("barrier") = f0[0].barrier->level, w.key("barrier_up") = f0[0].barrier->up;
                    w.key("monitoring") = (f0[0].barrier ? f0[0].barrier->daily : f0[0].lookback->daily) ? "daily" : "continuous";
                    const auto p = path_prices(s.market, f0[0]);
                    w.key("vol_barrier");
                    auto v = w.object();
                    w.key("one_vol") = p.one_vol, w.key("smile") = p.smile, w.key("european") = p.european, w.key("survival") = p.survival, w.key("has_smile") = s.market.smiles.count(f0[0].scalar) > 0;
                }
                if (const auto& f0 = trades[k].trade.flows; f0.size() == 1 && f0[0].american) {
                    const auto am = american_view(s.market, f0[0]);
                    w.key("vol_american");
                    auto v = w.object();
                    w.key("european") = am.european, w.key("price") = am.price, w.key("exercise") = am.exercise, w.key("now") = am.now;
                }
                if (!s.market.smiles.empty()) {
                    std::vector<StrikeVol> used;
                    for (const auto& f : trades[k].trade.flows)
                        if (auto v = strike_vol(s.market, f)) {  // a vol no dinheiro que o preço usa inclui a dos juros
                            const std::size_t x = s.market.scalar(f.scalar);
                            if (f.per.empty() && !f.lookback && v->years >= 1.0 / 12 && s.market.scalars[x].drift.rate_differential) v->atm = model_spot_vol(s.market, x, v->years);
                            used.push_back(*v);
                        }
                    if (!used.empty()) w.key("vol_atm") = used[0].atm, w.key("vol_strike") = used[0].atm * used[0].scale;
                    if (used.size() > 1) {  // uma por ponta: strike, vol no dinheiro, vol usada
                        w.key("vol_legs");
                        auto legs_ = w.array();
                        for (const auto& v : used) w.value(std::vector<double>{v.strike, v.atm, v.atm * v.scale});
                    }
                }
                w.key("solved_leg") = solved[k] ? static_cast<double>(*solved[k]) : -1.0;
            }
        }
        va(w, "before", q.before), va(w, "after", q.after), va(w, "alone", q.alone), va(w, "incremental", q.incremental());
        {  // moedas sem curva própria nos trades novos: de onde veio a taxa e quanto custa errar 1 ponto nela
            w.key("currencies");
            auto a = w.array();
            for (const auto& [pair, from] : s.market.currency_source) {
                double T = 0.0;
                for (std::size_t k = 0; k < trades.size(); ++k)
                    if (rows[k][11] == pair) T = std::max(T, trades[k].maturity);
                if (T == 0.0) continue;
                const auto& x = fx_pair(s.market, pair);
                Vas drift{};
                for (const auto* side : {&q.sens_after, &q.sens_before})
                    for (const auto& r : *side)
                        if (r.kind == "curve" && r.factor == x.drift.foreign) add(drift, r.value, side == &q.sens_after ? 100.0 : -100.0);
                auto c = w.object();
                w.key("pair") = pair;
                w.key("source") = from.kind;
                w.key("last_quote") = from.last_quote;
                w.key("maturity") = T;
                w.key("spot") = x.S0;
                w.key("rate") = zero_rate(s.market, x.drift.foreign, T);
                w.key("vol") = x.vol;
                w.key("vol_pfe") = s.pfe ? s.pfe->spot_vol.at(pair).first : x.vol;
                va(w, "drift", drift);
            }
        }
        {
            w.key("commodities");
            auto a = w.array();
            for (const auto& [pair, i] : s.market.commodities) {
                double T = 0.0;
                for (std::size_t k = 0; k < trades.size(); ++k)
                    if (rows[k][11] == pair) T = std::max(T, trades[k].maturity);
                if (T == 0.0) continue;
                const auto& x = s.market.scalars[s.market.scalar(pair)];
                auto c = w.object();
                w.key("pair") = pair;
                w.key("name") = i.name;
                w.key("unit") = i.unit;
                w.key("spot_usd") = i.spot_usd;
                w.key("future_usd") = future_usd(s.market, pair, T);
                w.key("last_quote") = i.last_quote;
                w.key("maturity") = T;
                w.key("spot") = x.S0;
                w.key("vol_usd") = i.vol_usd;
                const auto usd = commodity_corr(s.market, pair);
                const double sx = fx_pair(s.market, "USDBRL").vol;
                bool fixed = false;
                for (std::size_t k = 0; k < trades.size(); ++k) fixed = fixed || (rows[k][11] == pair && rows[k][0].find("_cmdq") != std::string::npos);
                w.key("corr_usd") = usd.corr;
                w.key("quanto") = fixed;  // o futuro que o quanto usa, e com a correlacao 10 pontos acima e abaixo
                w.key("quanto_future") = quanto_future(s.market, pair, T);
                w.key("quanto_future_up") = quanto_future(s.market, pair, T) * std::exp(-0.10 * usd.vol * sx * T);
                w.key("quanto_future_dn") = quanto_future(s.market, pair, T) * std::exp(0.10 * usd.vol * sx * T);
                w.key("vol") = x.vol;
                w.key("vol_pfe") = s.pfe ? s.pfe->spot_vol.at(pair).first : x.vol;
            }
        }
        {
            w.key("credits");
            auto a = w.array();
            for (std::size_t k = 0; k < trades.size(); ++k) {
                const GenericTrade& t = trades[k].trade;
                if (!t.reference) continue;
                const CreditInfo& i = s.market.credits.at(t.reference->curve);
                const double fx = i.pair.empty() ? 1.0 : fx_pair(s.market, i.pair).S0;
                const auto l = cds_legs(s.market, t.reference->curve, static_cast<int>(std::lround(trades[k].maturity * kDaysPerYear)));
                auto c = w.object();
                w.key("name") = t.reference->curve;
                w.key("currency") = i.pair.empty() ? "R$" : currency(i.pair);
                w.key("side") = number(rows[k][1]);
                w.key("recovery") = i.recovery;
                w.key("vol") = i.vol;
                w.key("last_quote") = i.last_quote;
                w.key("maturity") = trades[k].maturity;
                w.key("par") = l.par();
                w.key("level") = levels[k];
                w.key("default_prob") = 1.0 - std::exp(-curve_integral(s.market.curves[s.market.curve(t.reference->curve)].f0, trades[k].maturity));
                w.key("joint") = t.reference->joint;
                w.key("payoff") = t.reference->payoff * fx;  // em R$, se a referencia quebrar hoje; com sinal
            }
        }
        w.key("mtm_before") = q.mtm_before;
        w.key("mtm_new") = q.mtm_new;
        w.key("bp_value") = q.bp_value;
        w.key("pfe_limit") = s.pfe_limit.count(set.set.id) ? s.pfe_limit.at(set.set.id) : 0.0;  // 0: sem limite cadastrado
        {
            w.key("fva");
            auto f = w.object();
            w.key("mean") = q.fva.mean;
            w.key("std_error") = q.fva.std_error;
            w.key("sd") = q.fva.sd;
            w.key("levels") = q.fva.levels;
            w.key("values") = q.fva.values;
            w.key("lo") = q.fva.lo;
            w.key("hi") = q.fva.hi;
            w.key("bins") = q.fva.bins;
        }
        {
            w.key("exposure");
            auto e = w.object();
            w.key("t") = q.t;
            w.key("epe_before") = q.epe_before, w.key("epe_after") = q.epe_after;
            w.key("ene_before") = q.ene_before, w.key("ene_after") = q.ene_after;
            w.key("pfe_before") = q.pfe_before, w.key("pfe_after") = q.pfe_after, w.key("pfe_alone") = q.pfe_alone;
        }
        {
            // Sensibilidades incrementais: depois menos antes
            std::map<std::tuple<std::string, std::string, std::size_t>, SensRow> d;
            for (const auto& r : q.sens_after) d[{r.kind, r.factor, r.bucket}] = r;
            for (const auto& r : q.sens_before) {
                auto& x = d.try_emplace({r.kind, r.factor, r.bucket}, SensRow{r.kind, r.factor, r.bucket, r.tenor, {}}).first->second;
                add(x.value, r.value, -1.0);
            }
            {
                // Juros e curvas futuras balde a balde, sem somar: o site leva aos vertices de cada curva (tools/vertices.py)
                w.key("curve_buckets");
                auto a = w.array();
                const auto cmd = dollar_commodities(s.market);
                for (std::size_t c = 0; c < s.market.curves.size(); ++c) {
                    const auto id = quoted_curve(s.market, cmd, c);
                    if (id.kind != "curve" && id.kind != "future") continue;
                    const auto from = d.lower_bound({id.kind, id.factor, 0});
                    if (from == d.end() || std::get<0>(from->first) != id.kind || std::get<1>(from->first) != id.factor) continue;
                    std::vector<double> forward = id.level;  // curva derivada: o nivel e o spread, e a taxa soma a base
                    if (id.kind == "curve" && s.market.curves[c].derived())
                        for (std::size_t j = 0; j < forward.size(); ++j) forward[j] += s.market.curves[s.market.base_of(c)].f0[j];
                    auto one = w.object();
                    w.key("kind") = id.kind;
                    w.key("factor") = id.factor;
                    w.key("forward") = forward;
                    w.key("rows");
                    auto rows_of = w.array();
                    for (auto it = from; it != d.end() && std::get<0>(it->first) == id.kind && std::get<1>(it->first) == id.factor; ++it) {
                        const Vas& v = it->second.value;
                        w.value(std::vector<double>{static_cast<double>(it->second.bucket), v[0], v[1], v[2], v[3]});
                    }
                }
            }
            // vega dos fatores PCA por +1% relativo na vol do fator; o resto na unidade do motor.
            // Curvas (delta e vega) por vértice: 0-3m, 3-6m, 6-12m e, daí em diante, por ano
            auto vertex = [](double t) { t += 1e-9; return t < 0.25 ? 0.0 : t < 0.5 ? 0.25 : t < 1.0 ? 0.5 : std::floor(t); };
            std::map<std::tuple<std::string, std::string, double>, Vas> g;
            for (const auto& [key, r] : d) {
                double k = 1.0, tenor = r.tenor;
                if (r.kind == "curve_vol") {
                    for (const auto& c : s.market.curves)
                        for (std::size_t j = 0; j < c.vol.size(); ++j)
                            if (c.factor_name(j) == r.factor) k = c.vol[j][r.bucket] / 1e-4 * 0.01;
                    tenor = vertex(r.tenor);
                } else if (r.kind == "curve" || r.kind == "future") {
                    tenor = vertex(r.tenor);
                }
                add(g[{r.kind, r.factor, tenor}], r.value, k);
            }
            w.key("sensitivities");
            auto a = w.array();
            for (const auto& [key, v] : g) {
                auto r = w.object();
                w.key("kind") = std::get<0>(key);
                w.key("factor") = std::get<1>(key);
                w.key("tenor") = std::get<2>(key);
                va(w, "value", v);
            }
        }
        {
            w.key("capital");
            auto c = w.object();
            w.key("cost") = kCapitalCost, w.key("ratio") = kCapitalRatio;
            w.key("method") = q.capital_after.method, w.key("why") = q.capital_after.why;
            for (const auto& [name, x] : {std::pair{"before", &q.capital_before}, std::pair{"after", &q.capital_after}})
                w.key(name) = std::vector<double>{x->ead, x->k_ccr, x->k_cva, x->ccr, x->cva};
        }
        if (part == "all") scenarios(w, q.scenarios), jumps(w, q.jumps_before, q.jumps_after);
        const auto done = std::chrono::steady_clock::now();
        auto span = [](auto from, auto to) { return std::chrono::duration<double>(to - from).count(); };
        w.key("seconds") = span(t0, done);
        {
            const QuoteTiming& q_t = q.timing;
            w.key("timing");
            auto times = w.object();
            w.key("load") = span(began, t0);   // mercado, curvas e carteiras
            w.key("setup") = span(t0, priced_from);  // trades e taxas ao par
            w.key("pfe") = q_t.pfe, w.key("va") = q_t.va, w.key("greeks") = q_t.greeks, w.key("stress") = q_t.stress;
            w.key("pfe_apart") = q_t.pfe_apart;
            w.key("sweep") = q_t.sweep, w.key("split") = q_t.split;
            w.key("stress_runs") = q_t.stress_runs;
            w.key("dates") = q.dates;
            w.key("grid") = set.set.csa ? margin_name(set.set.csa->margin_frequency_days) : "monthly";
            w.key("threads") = qf::default_threads();
        }
    }
    w.save(out);
    std::printf("%s: CVA %.0f  DVA %.0f  FVA %.0f (e.p. %.0f)  ColVA %.0f\n", set.set.id.c_str(), q.incremental()[0], q.incremental()[1],
                q.incremental()[2], q.fva.std_error, q.incremental()[3]);
    return 0;
}

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "erro: %s\n", e.what());
        return 1;
    }
}
