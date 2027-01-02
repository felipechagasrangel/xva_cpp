// Carteiras sintéticas por vários dias: rodada oficial, explain diário e armazenamento em CSV.
//
//   demo_carteiras                                    12 dias em out/xva_store
//   demo_carteiras --store out/teste --days 3 --paths 256
//   demo_carteiras --commodities data/commodities_ilustrativo.csv --fixings data/fixings_ilustrativo.csv
//   py tools/xva_dashboards.py out/xva_store --open   gera os dois dashboards
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "qf/threads.hpp"
#include "qf/xasset/explain.hpp"
#include "qf/xasset/explain_sample.hpp"
#include "xva_store.hpp"

using namespace qf::xa::gmc;
using Clock = std::chrono::steady_clock;
static double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

// Uma tarefa por netting set, cada motor com 1 thread: é a mesma divisão que se faz entre máquinas
static void parallel_for(std::size_t n, const std::function<void(std::size_t)>& f) {
    std::atomic<std::size_t> next{0};
    std::exception_ptr error;
    std::mutex mu;
    std::vector<std::thread> pool;
    for (unsigned k = 0; k < std::min<std::size_t>(n, qf::default_threads()); ++k)
        pool.emplace_back([&] {
            try {
                for (std::size_t i; (i = next++) < n;) f(i);
            } catch (...) {
                std::lock_guard<std::mutex> lock(mu);
                error = std::current_exception();
                next = n;
            }
        });
    for (auto& t : pool) t.join();
    if (error) std::rethrow_exception(error);
}

struct Day {
    Snapshot snap;
    std::vector<std::vector<std::unique_ptr<SetRun>>> runs;  // [carteira][netting set]
};

static int run(int argc, char** argv) {
    std::string store = "out/xva_store";
    int days = 12;
    std::size_t paths = 5000;
    std::uint64_t seed = 7;
    sample::DailyFiles files;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (i + 1 >= argc) throw std::invalid_argument("falta o valor de " + a);
        const std::string v = argv[++i];
        if (a == "--store") store = v;
        else if (a == "--days") days = std::stoi(v);
        else if (a == "--paths") paths = std::stoul(v);
        else if (a == "--market-seed") seed = std::stoull(v);
        else if (a == "--currencies") files.currencies = v;
        else if (a == "--commodities") files.commodities = v;
        else if (a == "--fixings") files.fixings = v;
        else if (a == "--smile") files.smile = v;
        else throw std::invalid_argument("opcoes: --store PASTA  --days N  --paths N  --market-seed N  --currencies ARQ.csv  --commodities ARQ.csv  --fixings ARQ.csv  --smile ARQ.csv");
    }
    if (days < 1) throw std::invalid_argument("--days >= 1");
    GenericConfig cfg = sample::daily_config(paths);
    cfg.n_threads = 1;
    sample::DailyBooks world({5, 4, 3, 4}, seed, files);
    world.add_initial_margin();
    std::printf(" XVA total (a deduzir de V(0)), em mil. Previsto = sensibilidades de D-1 x variacao do mercado.\n\n");
    std::printf(" %-10s %-12s %10s %10s | %9s %9s %9s %9s | %9s %9s\n", "data", "carteira", "D-1", "D", "tempo", "mercado",
                "credito+f", "posicao", "previsto", "slippage");
    std::unique_ptr<Day> prev;
    double t_off = 0.0, t_exp = 0.0, t_view = 0.0;
    for (int d = 0; d < days; ++d) {
        auto day = std::make_unique<Day>();
        day->snap = d ? world.next() : world.now();
        const Snapshot& s = day->snap;
        const auto mv = prev ? market_moves(prev->snap, s) : std::vector<MoveRow>{};
        xva_store::write_market(store, s, mv);
        // tarefas: um netting set de hoje, ou um de ontem que saiu
        struct Task {
            std::size_t book;
            const RatedSet *p = nullptr, *c = nullptr;
            const SetRun *pr = nullptr, *cr = nullptr;
            SetExplain x;
            double t_off = 0.0, t_exp = 0.0, t_view = 0.0;
            xva_store::SetViews views;
        };
        std::vector<Task> tasks;
        for (std::size_t b = 0; b < s.books.size(); ++b) {
            for (const auto& n : s.books[b].sets) tasks.push_back({b, nullptr, &n});
            const std::size_t end = tasks.size();
            for (std::size_t k = 0; prev && k < prev->snap.books[b].sets.size(); ++k) {
                const RatedSet* p = &prev->snap.books[b].sets[k];
                std::size_t j = end - s.books[b].sets.size();
                while (j < end && tasks[j].c->set.id != p->set.id) ++j;
                if (j == end) j = tasks.size(), tasks.push_back({b});
                tasks[j].p = p, tasks[j].pr = prev->runs[b][k].get();
            }
        }
        std::vector<std::unique_ptr<SetRun>> done(tasks.size());
        parallel_for(tasks.size(), [&](std::size_t k) {
            Task& t = tasks[k];
            auto t0 = Clock::now();
            if (t.c) done[k] = std::make_unique<SetRun>(official_run(s, *t.c, cfg)), t.cr = done[k].get();
            t.t_off = since(t0), t0 = Clock::now();
            if (prev) t.x = explain_set(prev->snap, t.p, t.pr, s, t.c, t.cr, mv, cfg);
            t.t_exp = since(t0), t0 = Clock::now();
            if (t.c) t.views = {cash_flows(s.market, t.cr->engine.netting_sets()[0].trades, &t.cr->engine.netting_sets()[0]), xva_profile(t.cr->r, t.cr->engine.xva_curves()), stress_set(s, *t.c, *t.cr, cfg), jump_ladder(s, *t.c, t.cr->r, cfg).rows};
            t.t_view = since(t0);
        });
        std::vector<CapitalInput> bank;  // o capital de CVA diversifica entre todas as contrapartes, de todas as carteiras
        for (std::size_t k = 0; k < tasks.size(); ++k)
            if (tasks[k].c) bank.push_back({tasks[k].c, done[k].get()});
        const auto capital = capital_rows(s, bank);
        std::size_t next = 0;
        for (Task& t : tasks)
            if (t.c) t.views.capital = capital[next++];
        day->runs.resize(s.books.size());
        for (std::size_t b = 0; b < s.books.size(); ++b) {
            xva_store::BookResult out;
            const Book& book = s.books[b];
            out.id = book.id, out.book = &book;
            for (std::size_t k = 0; k < tasks.size(); ++k) {
                Task& t = tasks[k];
                if (t.book != b) continue;
                out.seconds_official += t.t_off, out.seconds_explain += t.t_exp;
                if (prev) out.explain.push_back(std::move(t.x));
                if (t.p) out.credit.emplace_back(t.p->set.id, credit_moves(prev->snap, *t.p, s, t.c));
                if (!t.c) continue;
                t_view += t.t_view;
                out.views.push_back(std::move(t.views));
                out.runs.push_back(done[k].get());
                day->runs[b].push_back(std::move(done[k]));
                for (const auto& q : t.c->set.trades) {
                    double T = 0.0;
                    for (const auto& f : q.flows) T = std::max(T, f.t_pay);
                    for (const auto& l : q.cdi) T = std::max(T, l.pay_dates.back());
                    for (const auto& l : q.floats) T = std::max(T, l.pay_dates.back());
                    const auto& i = world.info().at(q.id);
                    out.positions.push_back({t.c->set.id, q.id, i.product, i.notional, T});
                }
            }
            t_off += out.seconds_official, t_exp += out.seconds_explain;
            xva_store::write_book(store, s, prev ? prev->snap.date : "", out, cfg);
            if (!prev) continue;
            double v0 = 0.0, v1 = 0.0, time = 0.0, mkt = 0.0, cred = 0.0, pos = 0.0, pred = 0.0;
            for (const auto& x : out.explain) {
                v0 += total(x.previous), v1 += total(x.current);
                for (const auto& r : x.rows) {
                    const double a = total(r.actual);
                    if (r.effect <= Effect::Fixing) time += a;
                    else if (r.effect <= Effect::Vol) mkt += a, pred += total(r.predicted);
                    else if (r.effect <= Effect::Funding) cred += a;
                    else pos += a;
                }
            }
            std::printf(" %-10s %-12s %10.1f %10.1f | %9.1f %9.1f %9.1f %9.1f | %9.1f %9.1f\n", s.date.c_str(), book.id.c_str(), v0 / 1e3,
                        v1 / 1e3, time / 1e3, mkt / 1e3, cred / 1e3, pos / 1e3, pred / 1e3, (mkt - pred) / 1e3);
        }
        prev = std::move(day);
    }
    std::printf("\n CPU das rodadas oficiais (deltas e vegas): %.1f s    CPU do explain: %.1f s    de fluxos e estresse: %.1f s    gravado em %s\n", t_off, t_exp, t_view, store.c_str());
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
