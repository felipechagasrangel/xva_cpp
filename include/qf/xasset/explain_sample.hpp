#pragma once
// Carteiras SINTÉTICAS que evoluem dia a dia, para o teste e o demo de explain.hpp.
// Mercado, ratings, trades e eventos são inventados. Os nomes são genéricos de propósito.

#include <chrono>
#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "qf/xasset/commodity.hpp"
#include "qf/xasset/smile.hpp"
#include "qf/xasset/currency.hpp"
#include "qf/xasset/explain.hpp"
#include "qf/xasset/generic_mc_sample.hpp"

namespace qf::xa::gmc::sample {

struct TradeInfo {
    std::string product;
    double notional = 0.0;
};

// Arquivos opcionais da rodada (CSV). Moedas e commodities somam fatores e trades sem mexer no que já havia
struct DailyFiles {
    std::string currencies;   // currency.hpp: dois trades de cada
    std::string commodities;  // commodity.hpp: quatro trades de cada
    std::string fixings;      // fixings.hpp: PTAX e preços oficiais. Vazio: o fixing do dia é o spot
    std::string smile;        // smile.hpp: vol por delta ou strike. As cotações ficam paradas; os strikes são refeitos todo dia
};

class DailyBooks {
public:
    explicit DailyBooks(std::vector<int> sets_per_book = {5, 4, 3, 4}, std::uint64_t seed = 7, const DailyFiles& files = {})
        : rng_(seed), ccy_rng_(seed + 1), cmd_rng_(seed + 2) {
        Size z;
        z.years = 6.0;
        s_.market = market(z);
        s_.market.vol_source = "sintetica";
        if (!files.currencies.empty()) s_.market = add_currencies(s_.market, files.currencies);
        plain_ = s_.market;
        GenericMarket history = plain_;  // as vols do primeiro dia, paradas; as dos VAs andam todo dia
        if (!files.commodities.empty()) {
            history = add_commodities(plain_, files.commodities, true);
            s_.market = add_commodities(plain_, files.commodities);
            for (const auto& r : read_commodities(files.commodities))  // na ordem do arquivo, que é a do mercado
                for (const auto& d : dollar_commodities(s_.market))
                    if (r.quote.code == d.code) goods_.push_back({r.quote, quoted_curve(s_.market, {d}, d.y).level});
        }
        s_.pfe = real_world(s_.market, history);
        if (!files.smile.empty()) smile_ = read_smiles(files.smile), s_.market = add_smiles(std::move(s_.market), smile_);
        if (!files.fixings.empty()) s_.fixings = read_fixings(files.fixings, day_of);
        const double level[] = {0.004, 0.008, 0.016, 0.035, 0.070};
        for (std::size_t r = 0; r < 5; ++r) {
            StepCurve h{{1, 3, 5}, {}};
            for (double k : {0.7, 0.9, 1.1, 1.25}) h.values.push_back(level[r] * k);
            s_.hazard[kRatings[r]] = h;
            s_.asset_classes["EQ1"] = SupervisoryClass::Equity;
        }
        s_.own.hazard = StepCurve{{1, 3, 5}, {0.010, 0.013, 0.016, 0.018}};
        s_.fund.borrow = StepCurve{{1, 3, 5}, {0.008, 0.010, 0.012, 0.013}};
        s_.fund.lend = StepCurve{{1, 3, 5}, {0.003, 0.0035, 0.004, 0.004}};
        s_.col_rec = StepCurve{{1, 3, 5}, {0.001, 0.001, 0.001, 0.001}};
        s_.col_post = StepCurve{{1, 3, 5}, {0.0005, 0.0005, 0.0005, 0.0005}};
        s_.date = date();
        for (std::size_t b = 0; b < sets_per_book.size(); ++b) {
            Book book;
            book.id = "CARTEIRA_" + std::to_string(b + 1);
            for (int n = 0; n < sets_per_book[b]; ++n) {
                RatedSet r;
                r.set.id = "C" + std::to_string(b + 1) + "-NS" + std::to_string(n + 1);
                r.rating = kRatings[static_cast<std::size_t>(pick(1, 4))];
                bias_[r.set.id] = pick(0, 3) ? 0.8 : 0.25;  // chance de recebermos a perna fixa
                static const std::map<std::string, double> limit{{"AAA", 100e6}, {"AA", 80e6}, {"A", 70e6}, {"BBB", 60e6}, {"BB", 50e6}};
                s_.pfe_limit[r.set.id] = limit.at(r.rating);  // inventado
                const int kind = pick(0, 3);
                if (kind >= 2) r.set.csa = csa(kind == 2 ? 3e6 : 0.0, kind == 2 ? 1e6 : 5e5);
                const int trades = pick(3, 7);
                for (int k = 0; k < trades; ++k) r.set.trades.push_back(trade(r.set.id, k == 1 && n % 2 ? pick(4, 9) : 0));
                book.sets.push_back(std::move(r));
            }
            s_.books.push_back(std::move(book));
        }
        add_currency_trades();
        add_commodity_trades();
    }

    const Snapshot& now() const { return s_; }
    const std::map<std::string, TradeInfo>& info() const { return info_; }

    // Margem inicial INVENTADA nos netting sets com CSA: 4% do notional, caindo a cada ano. A cada dois, um é em dólar
    void add_initial_margin() {
        bool dollar = false;
        for (auto& b : s_.books)
            for (auto& r : b.sets) {
                if (!r.set.csa) continue;
                double N = 0.0;
                for (const auto& t : r.set.trades) N += info_.at(t.id).notional;
                InitialMargin m;
                for (double share : {1.0, 0.75, 0.50, 0.30, 0.15, 0.05})
                    m.t.push_back(static_cast<double>(m.t.size())), m.amount.push_back(std::round(0.04 * N * share / (dollar ? 5.4 : 1.0) / 1e4) * 1e4), m.remuneration.push_back(0.002);
                if (dollar) m.pair = "USDBRL";
                r.set.margin = std::move(m), dollar = !dollar;
            }
    }

    // O próximo dia útil. `events` = false: só o tempo e o mercado andam.
    const Snapshot& next(bool events = true) {
        const Snapshot prev = s_;
        ++s_.day;
        s_.date = date();
        move_market(s_.day == 7 ? 3.0 : 1.0);  // dia 7: estresse
        for (auto& b : s_.books) {
            for (auto& r : b.sets) {
                std::vector<GenericTrade> live;
                for (const auto& t : r.set.trades)
                    if (auto a = age(t, 1, s_.market, prev.market, &s_.fixings, s_.day)) live.push_back(std::move(*a));
                r.set.trades = std::move(live);
                if (r.set.margin) r.set.margin = roll_margin(std::move(*r.set.margin), 1);
            }
            if (events) book_events(b);
            std::erase_if(b.sets, [](const RatedSet& r) { return r.set.trades.empty(); });
        }
        if (events) scripted();
        return s_;
    }

    // Dia útil número `day` (0 = 05/01/2026) e o inverso. Segunda a sexta, sem feriados: no trabalho, o calendário real
    static std::string date_of(int day) {
        using namespace std::chrono;
        const int week = day >= 0 ? day / 5 : -((4 - day) / 5);
        const year_month_day q{kStart + days{7 * week + (day - 5 * week)}};
        char o[40];
        std::snprintf(o, sizeof o, "%04d-%02u-%02u", int(q.year()), unsigned(q.month()), unsigned(q.day()));
        return o;
    }
    static int day_of(const std::string& date) {
        using namespace std::chrono;
        bool ok = date.size() == 10 && date[4] == '-' && date[7] == '-';
        for (std::size_t i = 0; ok && i < 10; ++i) ok = i == 4 || i == 7 || (date[i] >= '0' && date[i] <= '9');
        const year_month_day q = ok ? year{std::stoi(date.substr(0, 4))} / std::stoi(date.substr(5, 2)) / std::stoi(date.substr(8, 2)) : year_month_day{};
        if (!ok || !q.ok()) throw std::invalid_argument("data invalida: " + date);
        const int n = static_cast<int>((sys_days{q} - kStart).count());
        const int week = n >= 0 ? n / 7 : -((6 - n) / 7), rest = n - 7 * week;
        if (rest > 4) throw std::invalid_argument("data que nao e dia util: " + date);
        return 5 * week + rest;
    }

private:
    static constexpr std::chrono::sys_days kStart{std::chrono::year{2026} / 1 / 5};
    static constexpr const char* kRatings[] = {"AAA", "AA", "A", "BBB", "BB"};
    double uniform() { return (static_cast<double>(rng_() >> 11) + 0.5) * 0x1.0p-53; }
    double normal() { return qf::inverse_normal(uniform()); }
    int pick(int a, int b) { return a + static_cast<int>(uniform() * (b - a + 1)); }
    static Csa csa(double threshold, double mta) {
        Csa c;
        c.margin_frequency_days = kDaysPerBucket;  // mensal, como a grade destas carteiras
        c.threshold_cpty = c.threshold_own = threshold;
        c.mta_cpty = c.mta_own = mta;
        return c;
    }

    std::string date() const { return date_of(s_.day); }

    GenericTrade trade(const std::string& set, int short_days = 0) {
        const std::string id = "T" + std::to_string(1000 + n_++);
        const int days = short_days ? short_days : pick(130, 1250);
        const double T = days / double(kDaysPerYear), N = 1e6 * pick(5, 40);
        const bool rec = uniform() < bias_.at(set);
        const double part = std::exp(0.13 * (0.5 - std::fmod(T, 0.5)));  // CDI já acumulado no 1o cupom
        GenericTrade t;
        TradeInfo i{"", N};
        switch (pick(0, 5)) {
            case 0:
            case 1: t = fixed_vs_cdi(id, "DI", 0.145 + 0.001 * pick(-8, 8), T, N, rec, 0.5, part), i.product = "Pre x CDI"; break;
            case 2: t = fixed_vs_cdi(id, "NTNB", 0.140 + 0.001 * pick(-8, 8), T, N, rec, 0.5, part), i.product = "Real x CDI"; break;
            case 3:
                t = foreign_vs_cdi(id, "DI", "USDBRL", 0.04, T, N / 5.4, N, rec), i.product = "USD x CDI";
                t.cdi[0].accrued = part;
                break;
            case 4:
                t = forward_on(id, "DI", "USDBRL", 5.4 * std::exp(0.10 * T), T - 2.0 / kDaysPerYear, T, (rec ? 1.0 : -1.0) * N / 5.4);
                i.product = "NDF USD";
                break;
            default:
                t = option_on(id, "DI", "EQ1", 60.0, T, N / 60.0, rec), i.product = rec ? "Call EQ1" : "Put EQ1";
        }
        info_[id] = i;
        return t;
    }

    // Um NDF e um swap de taxa fixa por moeda, ao par, em netting sets que já existem
    void add_currency_trades() {
        std::size_t k = 0;
        for (const auto& [pair, from] : s_.market.currency_source) {
            const auto& x = s_.market.scalars[s_.market.scalar(pair)];
            const std::string ccy = x.drift.foreign, id = "M" + std::to_string(100 + 2 * k);
            auto& sets = s_.books[k % s_.books.size()].sets;
            const double T = 2.0, rf = zero_rate(s_.market, ccy, T), F = x.S0 * std::exp((zero_rate(s_.market, "DI", T) - rf) * T), N = 20e6;
            const bool rec = k % 2 == 0;
            sets[k / s_.books.size() % sets.size()].set.trades.push_back(forward_on(id + "F", "DI", pair, F, T - 2.0 / kDaysPerYear, T, (rec ? 1.0 : -1.0) * N / x.S0));
            sets[(k / s_.books.size() + 1) % sets.size()].set.trades.push_back(foreign_vs_cdi(id + "S", "DI", pair, rf, T, N / x.S0, N, rec));
            info_[id + "F"] = {"NDF " + ccy, N}, info_[id + "S"] = {ccy + " x CDI", N};
            ++k;
        }
    }

    // Quatro trades por commodity: termo em R$, NDF asiático em US$ com a PTAX de cada dia, call asiática em US$ com a PTAX
    // final (na segunda, na quarta...: com a de cada dia), e call ou put quanto. As duas médias fixam já nos primeiros dias
    void add_commodity_trades() {
        std::size_t k = 0;
        for (const auto& d : dollar_commodities(s_.market)) {
            const std::string pair = d.code + "BRL", id = "K" + std::to_string(100 + 10 * k);
            const double X = s_.market.scalars[d.X].S0, N = 10e6, q = N / s_.market.scalars[d.C].S0;
            auto years = [](int n) { return n / double(kDaysPerYear); };
            auto window = [&](int a, int n) {
                std::vector<AverageFixing> w;
                for (int i = 0; i < n; ++i) w.push_back({years(a + i), 1.0 / n, {}});
                return w;
            };
            const double sign = k % 2 ? -1.0 : 1.0;
            CommodityDeal termo{pair}, asian{pair}, call{pair}, quanto{pair};
            termo.t_fix = years(250), termo.T_pay = years(252), termo.quantity = sign * q;
            termo.K = future_usd(s_.market, pair, 1.0) * X * std::exp(zero_rate(s_.market, "DI", 1.0) - zero_rate(s_.market, "USD", 1.0));
            asian.fx = CommodityFx::Dollar, asian.average = window(3, 21), asian.T_pay = years(25), asian.quantity = -sign * q;
            asian.K = future_usd(s_.market, pair, years(13));
            call.fx = CommodityFx::Dollar, call.pay = CommodityPay::Call, call.average = window(4, 42), call.final_ptax = k % 2 == 0;
            call.T_pay = years(47), call.quantity = q, call.K = future_usd(s_.market, pair, years(25));
            quanto.fx = CommodityFx::Quanto, quanto.pay = k % 2 ? CommodityPay::Put : CommodityPay::Call, quanto.fixed_fx = X;
            quanto.t_fix = years(250), quanto.T_pay = years(252), quanto.quantity = q, quanto.K = future_usd(s_.market, pair, 1.0);
            const std::pair<const char*, const CommodityDeal*> all[] = {{"Termo em R$", &termo}, {"NDF asiatico em US$", &asian}, {"Call asiatica em US$", &call}, {quanto.pay == CommodityPay::Put ? "Put quanto" : "Call quanto", &quanto}};
            for (std::size_t i = 0; i < 4; ++i) {
                auto& sets = s_.books[(k + i) % s_.books.size()].sets;
                const std::string name = id + "ABCD"[i];
                sets[(k + i) % sets.size()].set.trades.push_back(commodity_trade(name, *all[i].second));
                info_[name] = {all[i].first + (" " + d.code), N};
            }
            ++k;
        }
    }
    // O preço em US$ (com a correlação do dólar), a curva futura e a vol de cada commodity andam, e o fator em reais é remontado
    void move_commodities(double k) {
        plain_ = s_.market;
        if (goods_.empty()) return;
        auto normal = [&] { return qf::inverse_normal((static_cast<double>(cmd_rng_() >> 11) + 0.5) * 0x1.0p-53); };
        const double sdt = k * std::sqrt(1.0 / kDaysPerYear);
        for (auto& g : goods_) {
            const double rho = g.quote.corr.at("USDBRL"), z = k > 1.0 ? -1.0 : rho * dollar_ + std::sqrt(1.0 - rho * rho) * normal(), slope = 0.004 * k * normal();
            g.quote.spot_usd *= std::exp(g.quote.vol * sdt * z);
            g.quote.vol *= std::exp(0.012 * k * normal());
            g.slope = roll_curve(g.slope, 1);
            for (std::size_t j = 0; j < g.slope.size(); ++j) g.slope[j] += slope * std::exp(-static_cast<double>(j) / 6.0);
            s_.market = add_commodity(std::move(s_.market), g.quote);
            for (const auto& d : dollar_commodities(s_.market))
                if (d.code == g.quote.code)
                    for (std::size_t j = 0; j < g.slope.size(); ++j) s_.market.curves[d.y].f0[j] = d.rate(s_.market, j) - g.slope[j];
        }
    }

    void move_market(double k) {
        s_.market = roll_market(plain_, 1);
        const double sdt = k * std::sqrt(1.0 / kDaysPerYear);
        auto ccy_normal = [&] { return qf::inverse_normal((static_cast<double>(ccy_rng_() >> 11) + 0.5) * 0x1.0p-53); };
        auto implied = [&](const std::string& curve) {  // a taxa tirada do termo: vol zero no modelo, mas muda de um dia para o outro
            return std::any_of(s_.market.currency_source.begin(), s_.market.currency_source.end(), [&](const auto& q) { return q.first == curve + "BRL"; });
        };
        for (auto& c : s_.market.curves) {
            if (implied(c.name)) {
                const double z = 0.0005 * k * ccy_normal();
                for (double& x : c.f0) x += z;
                continue;
            }
            if (c.derived()) {
                const double z = 0.0002 * k * normal();
                for (double& x : c.spread) x += z;
                continue;
            }
            for (const auto& row : c.vol) {
                const double z = sdt * (k > 1.0 ? 1.0 : normal());
                for (std::size_t j = 0; j < c.f0.size(); ++j) c.f0[j] += z * row[j];
            }
            const double v = std::exp(0.008 * k * (k > 1.0 ? 1.0 : normal()));
            for (auto& row : c.vol)
                for (double& x : row) x *= v;
        }
        for (auto& x : s_.market.scalars) {
            if (s_.market.currency_source.count(x.name)) {
                x.S0 *= std::exp(x.vol * sdt * (k > 1.0 ? 1.0 : ccy_normal()));
                x.vol *= std::exp(0.012 * k * ccy_normal());
                continue;
            }
            const double z = k > 1.0 ? (x.name == "USDBRL" ? 1.0 : -1.0) : normal();
            if (x.name == "USDBRL") dollar_ = z;
            x.S0 *= std::exp(x.vol * sdt * z);
            x.vol *= std::exp(0.012 * k * normal());
        }
        move_commodities(k);
        if (!smile_.empty()) s_.market = add_smiles(std::move(s_.market), smile_);
        for (auto& [r, h] : s_.hazard) {
            const double z = std::exp(0.02 * k * (k > 1.0 ? 1.0 : normal()));
            for (double& x : h.values) x *= z;
        }
        const double own = std::exp(0.01 * k * normal()), f = 1e-4 * k * normal();
        for (double& x : s_.own.hazard.values) x *= own;
        for (double& x : s_.fund.borrow.values) x += f;
        for (double& x : s_.fund.lend.values) x += 0.5 * f;
    }

    void book_events(Book& b) {
        if (b.sets.empty()) return;
        auto& r = b.sets[static_cast<std::size_t>(pick(0, static_cast<int>(b.sets.size()) - 1))];
        if (uniform() < 0.55) r.set.trades.push_back(trade(r.set.id));
        auto& q = b.sets[static_cast<std::size_t>(pick(0, static_cast<int>(b.sets.size()) - 1))];
        if (uniform() < 0.25 && q.set.trades.size() > 2) q.set.trades.erase(q.set.trades.begin());
    }
    void scripted() {  // migrações de rating e uma renegociação de CSA
        auto down = [&](std::size_t book) {  // o primeiro netting set que ainda pode piorar
            if (book >= s_.books.size()) return;
            for (auto& r : s_.books[book].sets)
                for (std::size_t k = 0; k + 1 < 5; ++k)
                    if (r.rating == kRatings[k]) {
                        r.rating = kRatings[k + 1];
                        return;
                    }
        };
        if (s_.day == 4) down(0);
        if (s_.day == 9) down(1);
        for (std::size_t b = 0; b < s_.books.size(); ++b)  // a margem inicial é recalculada, e sobe 20%
            if (s_.day == (b % 2 ? 8 : 3))
                for (auto& r : s_.books[b].sets)
                    if (r.set.margin)
                        for (double& a : r.set.margin->amount) a *= 1.2;
        if (s_.day == 6)
            for (auto& b : s_.books)
                for (auto& r : b.sets)
                    if (r.set.csa && r.set.csa->threshold_cpty > 0.0) {
                        r.set.csa->threshold_cpty = r.set.csa->threshold_own = 1.5e6;
                        return;
                    }
    }

    Snapshot s_;
    std::mt19937_64 rng_, ccy_rng_, cmd_rng_;  // moedas e commodities à parte: ligá-las não muda o resto da carteira
    GenericMarket plain_;                      // o mercado sem as commodities, que são remontadas todo dia
    struct Good {
        NewCommodity quote;
        std::vector<double> slope;  // da curva futura, por balde
    };
    std::vector<Good> goods_;
    SmileQuotes smile_;
    double dollar_ = 0.0;  // o choque do dólar no dia, em desvios
    std::map<std::string, TradeInfo> info_;
    std::map<std::string, double> bias_;
    int n_ = 0;
};

inline GenericConfig daily_config(std::size_t paths) {
    GenericConfig c;
    c.n_paths = paths;
    c.event_nodes = c.stable_draws = true;
    c.funding_collateral = FundingCollateral::FromCsa;
    c.mta_smooth = 0.10;  // sem o termo de fronteira, os deltas com MTA saem errados
    return c;
}

}  // namespace qf::xa::gmc::sample
