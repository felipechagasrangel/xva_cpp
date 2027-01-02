#pragma once
// CÁLCULO: cada netting set, sozinho ou num Monte Carlo com outros (plan.hpp), e a soma deles (group.hpp). A saída por cenário, para
// juntar jobs, está em jobs.hpp.

#include "qf/xasset/book_io/case_reader.hpp"
#include "qf/xasset/book_io/jobs.hpp"
#include "qf/xasset/book_io/plan.hpp"

namespace qf::xa::book_io {

inline void trade_rows(const Case& c, const std::vector<TradeValue>& v, CaseResult& out) {
    for (std::size_t k = 0; k < c.trades.size(); ++k) {
        const auto& t = c.trades[k];
        out.rows.push_back({"trade", t.id, t.product, "mtm", v[k].mtm, {}, t.notional_brl});
        for (std::size_t j = 0; j < t.legs.size() && j < v[k].legs.size(); ++j)
            out.rows.push_back({"perna", t.id + "/" + t.legs[j].first.substr(0, t.legs[j].first.find(':')), t.legs[j].first.substr(t.legs[j].first.find(':') + 1), "mtm", v[k].legs[j], {}, t.notional_brl});
    }
}

struct RunOptions {
    bool sensitivities = false;
    bool share = true;              // um Monte Carlo para vários netting sets, quando can_share deixa
    std::vector<std::string> only;  // vazio: todos
    bool none = false;              // job sem netting sets: só o índice
    std::string scenarios;          // pasta de saída onde gravar os cenários de cada netting set. Vazia: não grava
};

// Roda netting sets juntos. Com um só, é a rodada de sempre
inline void simulate(const Case& c, const std::vector<const gmc::RatedSet*>& in, gmc::GenericConfig cfg, const gmc::GenericMarket& mkt, bool sensitivities, const std::function<void(std::size_t, const gmc::GenericEngine&, gmc::GenericResult&)>& take) {
    using namespace gmc;
    std::vector<GenericNettingSet> sets;
    int last = 0;
    for (const RatedSet* n : in) sets.push_back(with_credit(c.data, n->rating, n->set)), last = std::max(last, GenericEngine::horizon(n->set));
    for (auto& s : sets)  // a margem inicial vai até o fim do próprio netting set, e não do vizinho mais longo
        if (const int own = GenericEngine::horizon(s); s.margin && own < last) s.margin->t.push_back(own / double(kDaysPerYear)), s.margin->amount.push_back(0.0), s.margin->remuneration.push_back(s.margin->remuneration.back());
    cfg.vega = cfg.gradients_by_set = sensitivities;
    const GenericEngine e = sets_engine(c.data, mkt, std::move(sets), cfg);
    GenericResult r = e.run(sensitivities ? SensMode::Hybrid : SensMode::None);
    for (std::size_t k = 0; k < in.size(); ++k) take(k, e, r);
}

// Cada netting set com os mesmos cenários: a soma deles dá o erro padrão e o PFE certos da carteira.
// Devolve o índice do job, com os netting sets da pasta inteira
inline JobIndex run_sets(const Case& c, const RunOptions& o, CaseResult& out, const std::function<void(const std::string&)>& progress = {}) {
    using namespace gmc;
    JobIndex index;
    std::vector<const RatedSet*> all;
    for (const Book& b : c.data.books)
        for (const RatedSet& n : b.sets) index.sets.push_back({n.set.id, b.id}), all.push_back(&n);
    for (const auto& id : o.only) {
        if (std::none_of(index.sets.begin(), index.sets.end(), [&](const JobSet& s) { return s.id == id; })) throw std::invalid_argument("netting set " + id + " nao existe, ou nao tem trades vivos");
        if (std::count(o.only.begin(), o.only.end(), id) > 1) throw std::invalid_argument("netting set " + id + " pedido duas vezes");
    }
    std::vector<std::size_t> todo;
    for (std::size_t k = 0; k < all.size() && !o.none; ++k)
        if (o.only.empty() || std::find(o.only.begin(), o.only.end(), index.sets[k].id) != o.only.end()) todo.push_back(k);

    GenericConfig cfg = c.config;
    cfg.path_values_by_set = cfg.pfe = cfg.pfe_grid = cfg.path_exposures = true;
    if (o.sensitivities) cfg.mta_smooth = 0.10;  // só muda os deltas
    const bool apart = c.data.pfe.has_value();  // o PFE tem vols próprias, e por isso outra simulação
    GenericConfig vas_cfg = cfg, pfe_cfg = cfg;
    vas_cfg.pfe = !apart, pfe_cfg.path_values_by_set = false;
    const GenericMarket pfe_mkt = apart ? simulation_market(c.data.market, *c.data.pfe) : GenericMarket{};
    std::map<std::string, double> size;
    for (const auto& t : c.trades) size[t.set] += t.notional_brl;
    Grouper group(cfg.pfe_quantile, cfg.antithetic, [&](int d) { return c.calendar.add(c.today, d); });

    // Lotes na ordem da pasta, para guardar poucas exposições na memória. Dentro do lote, junta quem tem a mesma grade
    constexpr std::size_t kMost = 32;
    constexpr double kBytes = 256e6;
    for (std::size_t from = 0, to = 0; from < todo.size(); from = to) {
        int longest = 0, often = kDaysPerBucket;
        for (; to < todo.size() && to - from < (o.share ? kMost : 1); ++to) {
            const auto& s = all[todo[to]]->set;
            const int l = std::max(longest, GenericEngine::horizon(s)), d = std::min(often, margin_days(s));
            if (to > from && 4.0 * static_cast<double>((to - from + 1) * cfg.n_paths) * l / d > kBytes) break;
            longest = l, often = d;
        }
        std::vector<SetResult> done(to - from);
        std::vector<std::vector<SensRow>> sens(to - from);
        std::vector<std::vector<std::size_t>> teams;
        std::map<int, std::size_t> team_of;  // frequência -> time
        for (std::size_t k = 0; k < done.size(); ++k) {
            const auto& n = *all[todo[from + k]];
            done[k].id = n.set.id, done[k].book = index.sets[todo[from + k]].book, done[k].notional = size[n.set.id];
            if (!can_share(n.set)) teams.push_back({k});
            else if (const auto [it, fresh] = team_of.emplace(margin_days(n.set), teams.size()); fresh) teams.push_back({k});
            else teams[it->second].push_back(k);
        }
        for (const auto& team : teams) {
            std::vector<const RatedSet*> in;
            std::string names;
            for (std::size_t k : team) in.push_back(all[todo[from + k]]), names += (names.empty() ? "" : " + ") + done[k].id;
            if (progress) progress(names);
            auto months = [&](std::size_t q) { return static_cast<std::size_t>(GenericEngine::horizon(in[q]->set) / kDaysPerBucket); };
            auto take = [&](std::size_t q, const GenericEngine& e, GenericResult& r) {
                SetResult& s = done[team[q]];
                auto& x = r.sets[q];
                s.mtm = e.dump_path(0).mtm[q], s.fca = r.funding[q].fca, s.fba = r.funding[q].fba, s.v = {x.cva, x.dva, r.funding[q].fva, x.colva, x.mva}, s.paths = std::move(x.paths);
                s.epe = at_months(r, x.epe), s.ene = at_months(r, x.ene);
                s.epe.resize(months(q)), s.ene.resize(months(q));
            };
            auto take_pfe = [&](std::size_t q, const GenericEngine&, GenericResult& r) {
                SetResult& s = done[team[q]];
                for (std::size_t m = 0; m < r.t_pfe.size(); ++m)
                    if (const int d = static_cast<int>(std::lround(r.t_pfe[m] * kDaysPerYear)); d < GenericEngine::horizon(in[q]->set)) s.pfe.emplace_back(d, r.sets[q].pfe[m]);
                s.exposure = std::move(r.sets[q].exposure);
                s.exposure.resize(months(q) * cfg.n_paths);
            };
            simulate(c, in, vas_cfg, c.data.market, o.sensitivities, [&](std::size_t q, const GenericEngine& e, GenericResult& r) {
                if (o.sensitivities) sens[team[q]] = sensitivity_rows(e, only(r, q), q);
                take(q, e, r);
                if (!apart) take_pfe(q, e, r);
            });
            if (apart) simulate(c, in, pfe_cfg, pfe_mkt, false, take_pfe);
        }
        for (std::size_t k = 0; k < done.size(); ++k) {
            group.add(done[k], out);
            for (auto& x : sens[k]) out.sens.push_back({done[k].id, std::move(x)});
            if (!o.scenarios.empty()) save_scenarios(o.scenarios, todo[from + k], done[k], index.sets[todo[from + k]]);
        }
    }
    if (o.only.empty() && !o.none) group.finish(out);
    index.days = out.days;
    return index;
}

}  // namespace qf::xa::book_io
