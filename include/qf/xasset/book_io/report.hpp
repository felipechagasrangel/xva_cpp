#pragma once
// CÁLCULO E SAÍDA: resultado.csv (trades, pernas, netting sets, carteiras e total), perfis.csv e sensibilidades.csv.

#include "qf/xasset/book_io/case_reader.hpp"
#include "qf/xasset/quote.hpp"

namespace qf::xa::book_io {

struct ResultRow {
    std::string level, id, group, measure;  // level: trade, perna, netting_set, carteira, total
    double value = 0.0;
    std::optional<double> std_error;
    double notional = 0.0;
};
struct ProfilePoint {
    std::string set;
    long day = 0;
    std::string measure;  // epe, ene, pfe
    double value = 0.0;
};
struct CaseResult {
    std::vector<ResultRow> rows;
    std::vector<ProfilePoint> profiles;
    std::vector<std::pair<std::string, gmc::SensRow>> sens;
};

inline void trade_rows(const Case& c, const std::vector<TradeValue>& v, CaseResult& out) {
    for (std::size_t k = 0; k < c.trades.size(); ++k) {
        const auto& t = c.trades[k];
        out.rows.push_back({"trade", t.id, t.product, "mtm", v[k].mtm, {}, t.notional_brl});
        for (std::size_t j = 0; j < t.legs.size() && j < v[k].legs.size(); ++j)
            out.rows.push_back({"perna", t.id + "/" + t.legs[j].first.substr(0, t.legs[j].first.find(':')), t.legs[j].first.substr(t.legs[j].first.find(':') + 1), "mtm", v[k].legs[j], {}, t.notional_brl});
    }
}

// Um netting set por vez, com os mesmos cenários: a soma dos cenários dá o erro padrão certo da carteira
inline void run_sets(const Case& c, bool sensitivities, const std::string& only, CaseResult& out, const std::function<void(const std::string&)>& progress = {}) {
    using namespace gmc;
    using Paths = std::vector<std::array<double, 4>>;
    struct Sum {
        double mtm = 0.0, fca = 0.0, fba = 0.0, notional = 0.0;
        Vas v{};
        Paths paths;
    };
    GenericConfig cfg = c.config;
    cfg.path_values = true;
    if (sensitivities) cfg.mta_smooth = 0.10;  // só muda os deltas
    std::map<std::string, double> size;
    for (const auto& t : c.trades) size[t.set] += t.notional_brl;
    auto rows = [&](const std::string& level, const std::string& id, const std::string& group, const Sum& s) {
        out.rows.push_back({level, id, group, "mtm", s.mtm, {}, s.notional});
        for (std::size_t m = 0; m < kVaNames.size(); ++m) {
            if (m >= 4) {  // MVA: não é simulado, e por isso não tem erro padrão
                out.rows.push_back({level, id, group, kVaNames[m], s.v[m], {}, s.notional});
                continue;
            }
            std::vector<double> x;
            for (const auto& p : s.paths) x.push_back(p[m]);
            out.rows.push_back({level, id, group, kVaNames[m], s.v[m], distribution(std::move(x), cfg.antithetic).std_error, s.notional});
        }
        out.rows.push_back({level, id, group, "fca", s.fca, {}, s.notional});
        out.rows.push_back({level, id, group, "fba", s.fba, {}, s.notional});
    };
    auto accumulate = [](Sum& a, const Sum& b) {
        a.mtm += b.mtm, a.fca += b.fca, a.fba += b.fba, a.notional += b.notional, add(a.v, b.v);
        if (a.paths.empty()) a.paths.resize(b.paths.size());
        for (std::size_t p = 0; p < b.paths.size(); ++p)
            for (std::size_t m = 0; m < 4; ++m) a.paths[p][m] += b.paths[p][m];
    };
    Sum all;
    for (const Book& b : c.data.books) {
        Sum book;
        for (const RatedSet& n : b.sets) {
            if (!only.empty() && n.set.id != only) continue;
            if (progress) progress(n.set.id);
            Sum s;
            auto take = [&](const GenericEngine& e, const GenericResult& r) {
                s.mtm = e.dump_path(0).mtm[0], s.fca = r.fca, s.fba = r.fba, s.v = vas(r), s.paths = r.paths, s.notional = size[n.set.id];
                const std::vector<double> epe = at_months(r, r.sets[0].epe), ene = at_months(r, r.sets[0].ene);
                for (std::size_t k = 0; k < epe.size(); ++k) {
                    const long day = c.calendar.add(c.today, static_cast<int>(k) * kDaysPerBucket);
                    out.profiles.push_back({n.set.id, day, "epe", epe[k]});
                    out.profiles.push_back({n.set.id, day, "ene", ene[k]});
                    if (k < r.sets[0].pfe.size()) out.profiles.push_back({n.set.id, day, "pfe", r.sets[0].pfe[k]});
                }
            };
            if (sensitivities) {
                const SetRun q = official_run(c.data, n, cfg);
                take(q.engine, q.r);
                for (auto& x : sensitivity_rows(q.engine, q.r)) out.sens.push_back({n.set.id, std::move(x)});
            } else {
                GenericConfig one = cfg;
                one.pfe = !c.data.pfe;
                const GenericEngine e = set_engine(c.data, c.data.market, n.rating, n.set, one);
                GenericResult r = e.run();
                if (c.data.pfe) r.sets[0].pfe = pfe_profile(c.data, n, cfg);
                take(e, r);
            }
            rows("netting_set", n.set.id, b.id, s);
            accumulate(book, s);
        }
        if (book.paths.empty()) continue;
        if (only.empty()) rows("carteira", b.id, "", book);
        accumulate(all, book);
    }
    if (all.paths.empty()) throw std::invalid_argument("netting set " + only + " nao existe, ou nao tem trades vivos");
    if (only.empty()) rows("total", "TOTAL", "", all);
}

inline void write_result(const CaseResult& r, const std::string& folder, bool profiles, bool sens) {
    std::filesystem::create_directories(folder);
    auto open = [&](const char* name) {
        std::ofstream f(folder + "/" + name, std::ios::binary);
        if (!f) throw std::runtime_error("nao consegui gravar " + folder + "/" + name);
        return f;
    };
    auto full = [](double x) {
        char b[40];
        std::snprintf(b, sizeof b, "%.17g", x);
        return std::string(b);
    };
    auto f = open("resultado.csv");
    f << "nivel,id,grupo,medida,valor,erro_padrao,notional_brl\n";
    for (const auto& x : r.rows) f << x.level << ',' << x.id << ',' << x.group << ',' << x.measure << ',' << full(x.value) << ',' << (x.std_error ? full(*x.std_error) : "") << ',' << num(x.notional) << '\n';
    // o que não foi calculado agora não pode ficar da rodada anterior
    if (!profiles) std::filesystem::remove(folder + "/perfis.csv");
    else {
        auto p = open("perfis.csv");
        p << "netting_set,data,medida,valor\n";
        for (const auto& x : r.profiles) p << x.set << ',' << iso(x.day) << ',' << x.measure << ',' << full(x.value) << '\n';
    }
    if (!sens) std::filesystem::remove(folder + "/sensibilidades.csv");
    else {
        auto s = open("sensibilidades.csv");
        s << "netting_set,tipo,fator,faixa,anos,cva,dva,fva,colva,mva\n";
        for (const auto& [id, x] : r.sens) s << id << ',' << x.kind << ',' << x.factor << ',' << x.bucket << ',' << num(x.tenor) << ',' << full(x.value[0]) << ',' << full(x.value[1]) << ',' << full(x.value[2]) << ',' << full(x.value[3]) << ',' << full(x.value[4]) << '\n';
    }
}

}  // namespace qf::xa::book_io
