#pragma once
// QUEM RODA COM QUEM. Divide os netting sets em jobs por custo, e diz quais podem dividir o mesmo Monte Carlo.
// Medições e regras: docs/integracao/distribuir.md

#include <map>
#include <numeric>
#include <set>

#include "qf/xasset/quote.hpp"

namespace qf::xa::book_io {

// Dias úteis entre chamadas de margem. Sem CSA, a grade é mensal
inline int margin_days(const gmc::GenericNettingSet& s) {
    int d = gmc::kDaysPerBucket;
    for (const auto& t : s.trades)
        if (const auto& c = t.csa ? t.csa : s.csa) d = std::min(d, c->margin_frequency_days);
    return d;
}

// Num Monte Carlo conjunto, a grade ganha as datas de pagamento dos vizinhos. Média, barreira, lookback e americana usam as datas
// da grade no preço: o número delas mudaria com a companhia. Esses netting sets rodam sozinhos. Os que dependem do crédito
// também: cada referência multiplica as contas do netting set dela.
inline bool can_share(const gmc::GenericNettingSet& s) {
    if (gmc::credit_dependent(s)) return false;
    for (const auto& t : s.trades)
        for (const auto& f : t.flows)
            if (!f.average.empty() || f.barrier || f.lookback || f.american || !f.credit.empty()) return false;
    return true;
}

// Custo relativo, para comparar jobs, e não para prever segundos. Medido: por volta de 1 us por 1.000 cenários, em 20 threads
struct SetCost {
    std::string id;
    double own = 0.0;               // o que não se divide: preço dos trades, ou tudo, se o netting set roda sozinho
    bool share = false;
    double market = 1.0;            // vezes que o mercado é percorrido: com AAD, a ida e a volta
    int step = 0, horizon = 0;      // dias úteis
    std::set<std::string> factors;  // curvas e ativos que os trades usam
};
inline double market_cost(int horizon, int step, std::size_t factors) {
    return static_cast<double>(horizon) / step * (100.0 + 15.0 * static_cast<double>(factors));
}

// `credit_runs`: quantas rodadas a mais o CR01 pede num netting set que depende do crédito
inline SetCost set_cost(const gmc::GenericNettingSet& s, bool share, bool sensitivities, std::size_t credit_runs) {
    using namespace gmc;
    SetCost c;
    c.id = s.id, c.share = share && can_share(s), c.step = margin_days(s), c.horizon = GenericEngine::horizon(s);
    double alive = 0.0, path = 0.0;  // fluxos vivos x dias, e o que cada data pede a mais nas opções que olham o caminho
    auto dates = [&](const std::vector<double>& t) {
        for (double x : t) alive += std::max(0.0, x * kDaysPerYear);
    };
    auto use = [&](const std::string& f) {
        if (!f.empty()) c.factors.insert(f);
    };
    for (const auto& t : s.trades) {
        c.own += static_cast<double>(GenericEngine::last_day(t)) / c.step;
        for (const auto& f : t.flows) {
            use(f.curve), use(f.scalar), use(f.per), alive += std::max(0.0, f.t_pay * kDaysPerYear);
            if (f.option) path += 15.0 * static_cast<double>(f.average.size());
            if (f.barrier) path += 150.0;
            if (f.lookback || f.american) path += 50.0;
        }
        for (const auto& l : t.cdi) dates(l.pay_dates);
        for (const auto& l : t.floats) use(l.curve), use(l.scalar), dates(l.pay_dates);
    }
    c.own += 1.2 * alive / c.step + path * c.horizon / c.step;
    const double market = market_cost(c.horizon, c.step, c.factors.size());
    const double once = c.own + market;  // uma rodada sem sensibilidades
    if (sensitivities) c.market = 2.0, c.own = 3.0 * once - c.market * market;  // com elas, umas 3 vezes mais
    if (!c.share) c.own += c.market * market;
    if (credit_dependent(s)) c.own = 2.0 * (c.own + static_cast<double>(credit_runs) * once);
    return c;
}

// O que um job já tem. Dois netting sets da mesma frequência dividem a simulação do mercado: o segundo só paga o que acrescenta
struct JobLoad {
    struct Team {
        int horizon = 0;
        std::set<std::string> factors;
    };
    double cost = 0.0;
    std::map<int, Team> teams;  // por frequência
    double with(const SetCost& s) const {
        if (!s.share) return cost + s.own;
        const auto it = teams.find(s.step);
        if (it == teams.end()) return cost + s.own + s.market * market_cost(s.horizon, s.step, s.factors.size());
        auto all = it->second.factors;
        all.insert(s.factors.begin(), s.factors.end());
        return cost + s.own + s.market * (market_cost(std::max(it->second.horizon, s.horizon), s.step, all.size()) - market_cost(it->second.horizon, s.step, it->second.factors.size()));
    }
    void add(const SetCost& s) {
        cost = with(s);
        if (!s.share) return;
        Team& t = teams[s.step];
        t.horizon = std::max(t.horizon, s.horizon), t.factors.insert(s.factors.begin(), s.factors.end());
    }
};

struct Plan {
    std::vector<std::size_t> job;  // de cada netting set
    std::vector<JobLoad> load;
};
// Do mais caro ao mais barato, cada um vai para o job que fica menos carregado com ele. O mesmo pedido dá sempre o mesmo plano:
// cada máquina o refaz e pega o seu pedaço, sem ninguém distribuir listas
inline Plan split_jobs(const std::vector<SetCost>& sets, std::size_t n) {
    Plan p{std::vector<std::size_t>(sets.size()), std::vector<JobLoad>(n)};
    std::vector<std::size_t> order(sets.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return JobLoad{}.with(sets[a]) > JobLoad{}.with(sets[b]); });
    for (std::size_t k : order) {
        std::size_t best = 0;
        for (std::size_t j = 1; j < n; ++j)
            if (p.load[j].with(sets[k]) < p.load[best].with(sets[k])) best = j;
        p.job[k] = best, p.load[best].add(sets[k]);
    }
    return p;
}

inline std::vector<SetCost> book_costs(const gmc::Snapshot& d, bool share, bool sensitivities) {
    std::vector<SetCost> out;
    for (const auto& b : d.books)
        for (const auto& n : b.sets) {
            std::size_t runs = 0;
            if (sensitivities && gmc::credit_dependent(n.set)) {
                runs = d.hazard.at(n.rating).values.size();
                std::set<std::string> others;
                gmc::for_each_third(n.set, [&](const gmc::Extinguisher& x) { others.insert(x.rating); });
                for (const auto& r : others) runs += d.hazard.at(r).values.size();
            }
            out.push_back(set_cost(n.set, share, sensitivities, runs));
        }
    return out;
}

}  // namespace qf::xa::book_io
