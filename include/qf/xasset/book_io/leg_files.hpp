#pragma once
// SWAPS, CAPS E FLOORS: pernas.csv (uma linha por perna) e fluxos.csv (uma linha por pagamento) -> GenericTrade.

#include <numeric>

#include "qf/xasset/book_io/case.hpp"
#include "qf/xasset/currency.hpp"
#include "qf/xasset/swap.hpp"

namespace qf::xa::book_io {

struct LegRow {
    const Row* row = nullptr;
    std::vector<const Row*> flows;  // na ordem do arquivo
    bool used = false;
};
using LegBook = std::map<std::string, std::vector<std::pair<std::string, LegRow>>>;  // trade -> (perna, linhas)

namespace detail {
using namespace qf::xa::gmc;

inline const std::vector<std::string>& leg_types() {
    static const std::vector<std::string> v{"pre", "cdi", "ipca", "ipca_reset", "usd", "sofr", "cap_cdi", "floor_cdi", "cap_sofr", "floor_sofr"};
    return v;
}

inline void read_legs(Case& c, Table& legs, Table& flows, LegBook& book) {
    read_table(legs, c.folder, "pernas.csv", {"trade", "perna", "lado", "tipo", "notional", "inicio"}, {"taxa", "percentual_cdi", "tenor", "acumulado", "fixing", "fixing_seguinte"}, false, c.issues);
    read_table(flows, c.folder, "fluxos.csv", {"trade", "perna", "data", "amortizacao"}, {}, false, c.issues);
    auto find = [&](const Row& r) -> LegRow* {
        for (auto& [name, l] : book[r.need("trade")])
            if (name == r.need("perna")) return &l;
        return nullptr;
    };
    for (const Row& r : legs.rows)
        c.issues.guard(legs.file, r.line, [&] {
            if (find(r)) throw std::invalid_argument("trade " + r.text("trade") + ": perna " + r.text("perna") + " repetida");
            book[r.need("trade")].push_back({r.need("perna"), {&r, {}, false}});
        });
    for (const Row& r : flows.rows)
        c.issues.guard(flows.file, r.line, [&] {
            LegRow* l = find(r);
            if (!l) throw std::invalid_argument("trade " + r.text("trade") + ": a perna " + r.text("perna") + " nao esta em pernas.csv");
            l->flows.push_back(&r);
        });
}

// Data útil; feriado e fim de semana passam para o dia útil seguinte, com aviso
inline long business_day(Case& c, const std::string& file, const Row& r, const std::string& column) {
    const long d = r.day(column), a = c.calendar.adjust(d);
    if (a != d) c.issues.warn(file, r.line, "coluna '" + column + "': " + iso(d) + " nao e dia util, e virou " + iso(a));
    return a;
}

struct BuiltLeg {
    GenericTrade trade;      // só esta perna
    std::string type;
    double notional_brl = 0.0;
    long last = 0;           // último pagamento
};

inline BuiltLeg build_leg(Case& c, const std::string& id, const LegRow& l, const std::string& pair) {
    const Row& r = *l.row;
    const auto& m = c.data.market;
    const std::string& type = r.one_of("tipo", leg_types());
    const bool option = type.compare(0, 4, "cap_") == 0 || type.compare(0, 6, "floor_") == 0;
    const bool sofr = type.find("sofr") != std::string::npos, cdi = type.find("cdi") != std::string::npos, foreign = sofr || type == "usd";
    const double sign = r.one_of("lado", {"recebe", "paga"}) == "recebe" ? 1.0 : -1.0, N = r.positive("notional");
    if (sofr && pair != "USDBRL") throw std::invalid_argument("perna de SOFR so em dolar");
    if (sofr && std::none_of(m.curves.begin(), m.curves.end(), [](const auto& q) { return q.name == "SOFR"; })) throw std::invalid_argument("falta a curva SOFR em curvas.csv");
    if (type.compare(0, 4, "ipca") == 0 && std::none_of(m.scalars.begin(), m.scalars.end(), [](const auto& q) { return q.name == "IPCA"; })) throw std::invalid_argument("falta o ativo IPCA em ativos.csv, com a curva DAP");

    SwapLeg s;
    s.kind = option ? (cdi ? LegKind::Cdi : LegKind::Sofr) : leg_kind(type);
    s.notional = sign * N;
    s.rate = type == "cdi" || type == "sofr" ? r.number("taxa", 0.0) : r.number("taxa");
    if (std::fabs(s.rate) > 0.60) throw std::invalid_argument("taxa " + r.text("taxa") + ": 13% se escreve 0.13");
    s.leverage = r.number("percentual_cdi", 1.0);
    if (type != "cdi" && r.has("percentual_cdi")) throw std::invalid_argument("percentual_cdi so vale na perna cdi");
    if (!(s.leverage > 0.0 && s.leverage <= 3.0)) throw std::invalid_argument("percentual_cdi " + r.text("percentual_cdi") + ": 110% do CDI se escreve 1.10");
    if (sofr) s.tenor = r.need("tenor");
    else if (r.has("tenor")) throw std::invalid_argument("tenor so vale nas pernas de SOFR");
    const int months = tenor_months(s.tenor);

    const long start = business_day(c, "pernas.csv", r, "inicio");
    if (l.flows.empty()) throw std::invalid_argument("trade " + id + ", perna " + r.text("perna") + ": sem pagamentos em fluxos.csv");
    s.start = c.years(start);
    long before = start, current = start;  // current: início do período em curso
    double sum = 0.0;
    for (const Row* f : l.flows) {
        const long d = business_day(c, "fluxos.csv", *f, "data");
        const double a = f->number("amortizacao");
        if (d <= before) throw std::invalid_argument("trade " + id + ", perna " + r.text("perna") + ": o pagamento de " + iso(d) + " (fluxos.csv:" + std::to_string(f->line) + ") nao vem depois de " + iso(before));
        if (a < 0.0) throw std::invalid_argument("trade " + id + ": amortizacao negativa em fluxos.csv:" + std::to_string(f->line));
        s.pay.push_back(c.years(d)), s.amort.push_back(a), s.alpha.push_back(static_cast<double>(d - before) / 360.0);
        sum += a, before = d;
        if (d <= c.today) current = d;
    }
    if (std::fabs(sum - N) > 1e-6 * N) throw std::invalid_argument("trade " + id + ", perna " + r.text("perna") + ": as amortizacoes somam " + num(sum) + ", e o notional e " + num(N) + ". A ultima linha leva o saldo que sobrou, mesmo sem troca de principal");
    BuiltLeg o;
    o.trade.id = id, o.type = type, o.last = before;
    o.notional_brl = N * (foreign ? m.scalars[m.scalar(pair)].S0 : 1.0);
    if (before <= c.today) return o;  // vencida

    const bool running = current < c.today, grows = type != "pre" && type != "usd" && !months, ipca = type == "ipca";
    if (grows && (ipca ? start < c.today : running)) {
        s.accrued = r.number("acumulado");
        const auto& curve = cdi ? "DI" : sofr ? "SOFR" : "DAP";
        const double t = -c.years(ipca ? start : current), f = cdi || sofr ? zero_rate(m, curve, 1.0 / 12) * s.leverage : 0.05;
        if (!(s.accrued > 0.5 && s.accrued < 20.0)) throw std::invalid_argument("acumulado " + r.text("acumulado") + ": e o fator desde o inicio do periodo (1.0123), e nao a taxa");
        if (std::fabs(std::log(s.accrued) - f * t) > std::max(0.01, 0.6 * f * t)) c.issues.warn("pernas.csv", r.line, "trade " + id + ": acumulado " + r.text("acumulado") + " em " + num(std::round(t * kDaysPerYear)) + " dias uteis, e eu esperava perto de " + num(std::round(1e4 * std::exp(f * t)) / 1e4) + ". Confira a data de inicio do acumulo");
    } else if (r.has("acumulado") && std::fabs(r.number("acumulado") - 1.0) > 1e-12) {
        throw std::invalid_argument(!grows ? "acumulado nao se aplica a esta perna" : "acumulado diferente de 1 num periodo que ainda nao comecou");
    }
    if (!months && (r.has("fixing") || r.has("fixing_seguinte"))) throw std::invalid_argument("fixing so vale em Term SOFR (tenor 1M, 3M, 6M ou 12M)");
    std::vector<std::optional<double>> fixed;
    if (months) {
        for (const char* k : {"fixing", "fixing_seguinte"}) {
            fixed.push_back(r.has(k) ? std::optional<double>(r.number(k)) : std::nullopt);
            if (fixed.back() && std::fabs(*fixed.back()) > 0.30) throw std::invalid_argument(std::string(k) + " " + r.text(k) + ": 4% se escreve 0.04");
        }
        if (running && !fixed[0]) throw std::invalid_argument("Term SOFR com periodo em curso pede o fixing");
        if (!fixed[1]) fixed.pop_back();
        s.fixing = fixed[0];
    }
    if (!option) {
        add_leg(o.trade, s, pair);
    } else {
        GenericFloatLeg f;  // o mesmo cronograma, sem principal
        f.curve = cdi ? "DI" : "SOFR", f.scalar = cdi ? "" : "USDBRL", f.tenor = s.tenor, f.principal = false, f.start = c.years(current), f.accrued = s.accrued;
        f.option = type[0] == 'c' ? RateOption::Cap : RateOption::Floor, f.strike = s.rate, f.compounded_strike = cdi;
        double left = N;
        for (std::size_t j = 0; j < s.pay.size(); ++j) {
            if (s.pay[j] <= 0.0) { left -= s.amort[j]; continue; }
            f.pay_dates.push_back(s.pay[j]), f.amort.push_back(s.amort[j]);
            if (!cdi) f.alpha.push_back(s.alpha[j]);
        }
        f.amort.back() += left - std::accumulate(f.amort.begin(), f.amort.end(), 0.0);
        f.notional = sign * left;
        o.trade.floats.push_back(std::move(f));
    }
    if (months) {
        auto& f = o.trade.floats.back();
        if (fixed.size() > f.pay_dates.size()) throw std::invalid_argument("fixing_seguinte num trade sem periodo seguinte");
        f.fixings = fixed;
        if (running && fixed.size() == 1 && f.pay_dates.size() > 1 && f.pay_dates[0] * kDaysPerYear < f.fixing_lag + 0.5)
            c.issues.warn("pernas.csv", r.line, "trade " + id + ": a Term SOFR do proximo periodo ja fixou. Informe fixing_seguinte; sem ele, vale a curva de hoje");
    }
    return o;
}
}  // namespace detail

}  // namespace qf::xa::book_io
