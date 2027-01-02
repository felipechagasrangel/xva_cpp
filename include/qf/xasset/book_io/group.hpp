#pragma once
// AGRUPAR netting sets em carteiras e no total. Serve à rodada única e ao agrupar_carteira: a conta é a mesma, na mesma ordem.
//
//   MtM, VAs, EPE, ENE   soma
//   erro padrão          dos cenários somados: o cenário k é o mesmo mercado em todos os netting sets (stable_draws)
//   PFE                  soma de max(V - C, 0) dos netting sets em cada cenário, e só então o quantil. Um cliente não compensa o outro.
//                        Nas datas mensais, que existem em todas as grades
//
// PERFIL DIÁRIO: interpola o quantil pronto, e não os cenários, que perderiam variância no meio do intervalo. A reta é em raiz
// do prazo, como cresce a incerteza: no primeiro mês, a reta no tempo daria quase 30% a menos no meio. Ver docs/integracao/distribuir.md

#include <array>
#include <filesystem>
#include <functional>
#include <tuple>

#include "qf/xasset/book_io/table.hpp"
#include "qf/xasset/quote.hpp"

namespace qf::xa::book_io {

struct ResultRow {
    std::string level, id, group, measure;  // level: trade, perna, netting_set, carteira, total
    double value = 0.0;
    std::optional<double> std_error;
    double notional = 0.0;
};
struct ProfilePoint {
    std::string level, id;
    int bd = 0;  // dias úteis desde hoje
    long day = 0;
    std::string measure;  // epe, ene, pfe
    double value = 0.0;
};
struct CaseResult {
    std::vector<ResultRow> rows;
    std::vector<ProfilePoint> profiles;  // dos netting sets, das carteiras e do total
    std::vector<std::pair<std::string, gmc::SensRow>> sens;
    std::vector<long> days;  // a data de cada dia útil, de hoje até o fim do perfil mais longo
};

// O que um netting set entrega ao agrupador
struct SetResult {
    std::string id, book;
    double mtm = 0.0, fca = 0.0, fba = 0.0, notional = 0.0;
    gmc::Vas v{};
    std::vector<std::array<double, 4>> paths;  // [cenário] CVA, DVA, FVA, ColVA
    std::vector<double> epe, ene;              // por mês
    std::vector<std::pair<int, double>> pfe;   // dia útil e valor, nas datas da grade dele
    std::vector<float> exposure;               // [mês * cenários + cenário]
};

class Grouper {
public:
    Grouper(double quantile, bool antithetic, std::function<long(int)> day) : quantile_(quantile), antithetic_(antithetic), day_(std::move(day)) {}

    // Os netting sets de uma carteira vêm em seguida, na ordem da pasta
    void add(const SetResult& s, CaseResult& out) {
        if (book_.id != s.book) close_book(out);
        book_.id = s.book;
        rows("netting_set", s.id, s.book, s, out);
        points("netting_set", s.id, s.epe, s.ene, s.pfe, out);
        accumulate(book_, s);
    }
    // Sem isto só saem os netting sets: uma carteira pela metade não é publicada
    void finish(CaseResult& out) {
        close_book(out);
        emit("total", "TOTAL", total_, out);
    }

private:
    struct Pool : SetResult {
        std::vector<double> sum;  // exposição somada
    };
    static void grow(std::vector<double>& a, const std::vector<double>& b) {
        if (a.size() < b.size()) a.resize(b.size());
        for (std::size_t k = 0; k < b.size(); ++k) a[k] += b[k];
    }
    static void accumulate(Pool& a, const SetResult& b) {
        a.mtm += b.mtm, a.fca += b.fca, a.fba += b.fba, a.notional += b.notional, gmc::add(a.v, b.v);
        if (a.paths.empty()) a.paths.resize(b.paths.size());
        if (a.paths.size() != b.paths.size()) throw std::invalid_argument(b.id + ": numero de cenarios diferente dos outros");
        for (std::size_t p = 0; p < b.paths.size(); ++p)
            for (std::size_t m = 0; m < 4; ++m) a.paths[p][m] += b.paths[p][m];
        grow(a.epe, b.epe), grow(a.ene, b.ene);
        if (a.sum.size() < b.exposure.size()) a.sum.resize(b.exposure.size());
        for (std::size_t k = 0; k < b.exposure.size(); ++k) a.sum[k] += b.exposure[k];
    }
    void close_book(CaseResult& out) {
        if (book_.paths.empty()) return;
        emit("carteira", book_.id, book_, out);
        accumulate(total_, book_);
        grow(total_.sum, book_.sum);
        book_ = {};
    }
    void emit(const std::string& level, const std::string& id, const Pool& p, CaseResult& out) const {
        rows(level, id, "", p, out);
        const std::size_t n = p.paths.size();
        std::vector<std::pair<int, double>> pfe;
        std::vector<double> x(n);
        for (std::size_t m = 0; (m + 1) * n <= p.sum.size() && n; ++m) {
            std::copy_n(p.sum.begin() + static_cast<std::ptrdiff_t>(m * n), n, x.begin());
            const auto q = x.begin() + static_cast<std::ptrdiff_t>(gmc::quantile_index(n, quantile_));
            std::nth_element(x.begin(), q, x.end());
            pfe.emplace_back(static_cast<int>(m) * gmc::kDaysPerBucket, *q);
        }
        points(level, id, p.epe, p.ene, pfe, out);
    }
    void rows(const std::string& level, const std::string& id, const std::string& group, const SetResult& s, CaseResult& out) const {
        out.rows.push_back({level, id, group, "mtm", s.mtm, {}, s.notional});
        for (std::size_t m = 0; m < gmc::kVaNames.size(); ++m) {
            std::optional<double> se;  // MVA: não é simulado, e por isso não tem erro padrão
            if (m < 4) {
                std::vector<double> x;
                for (const auto& p : s.paths) x.push_back(p[m]);
                se = gmc::distribution(std::move(x), antithetic_).std_error;
            }
            out.rows.push_back({level, id, group, gmc::kVaNames[m], s.v[m], se, s.notional});
        }
        out.rows.push_back({level, id, group, "fca", s.fca, {}, s.notional});
        out.rows.push_back({level, id, group, "fba", s.fba, {}, s.notional});
    }
    void points(const std::string& level, const std::string& id, const std::vector<double>& epe, const std::vector<double>& ene, const std::vector<std::pair<int, double>>& pfe, CaseResult& out) const {
        auto put = [&](int bd, const char* m, double v) {
            while (static_cast<int>(out.days.size()) <= bd) out.days.push_back(day_(static_cast<int>(out.days.size())));
            out.profiles.push_back({level, id, bd, out.days[static_cast<std::size_t>(bd)], m, v});
        };
        for (std::size_t k = 0; k < epe.size(); ++k) put(static_cast<int>(k) * gmc::kDaysPerBucket, "epe", epe[k]);
        for (std::size_t k = 0; k < ene.size(); ++k) put(static_cast<int>(k) * gmc::kDaysPerBucket, "ene", ene[k]);
        for (const auto& [bd, v] : pfe) put(bd, "pfe", v);
    }

    double quantile_;
    bool antithetic_;
    std::function<long(int)> day_;
    Pool book_, total_;
};

// Entre duas datas calculadas: reta em raiz do prazo
inline double between_dates(double q0, double q1, int d0, int d1, int d) {
    return q0 + (q1 - q0) * (std::sqrt(double(d)) - std::sqrt(double(d0))) / (std::sqrt(double(d1)) - std::sqrt(double(d0)));
}

inline std::ofstream open_out(const std::string& path) {
    std::ofstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("nao consegui gravar " + path);
    return f;
}
inline std::string full(double x) {
    char b[40];
    std::snprintf(b, sizeof b, "%.17g", x);
    return b;
}

// Um PFE por dia útil, até a última data calculada. `days`: a data de cada dia útil
inline void write_daily(const CaseResult& r, const std::string& folder) {
    auto f = open_out(folder + "/perfis_diarios.csv");
    f << "nivel,id,data,pfe,origem\n";
    const ProfilePoint* last = nullptr;
    for (const auto& x : r.profiles) {
        if (x.measure != "pfe") continue;
        if (last && last->level == x.level && last->id == x.id)
            for (int d = last->bd + 1; d < x.bd; ++d)
                f << x.level << ',' << x.id << ',' << iso(r.days.at(static_cast<std::size_t>(d))) << ',' << full(between_dates(last->value, x.value, last->bd, x.bd, d)) << ",interpolado\n";
        f << x.level << ',' << x.id << ',' << iso(x.day) << ',' << full(x.value) << ",calculado\n";
        last = &x;
    }
}

struct OutputOptions {
    bool profiles = true, daily = false;
};
// O que não foi calculado agora não pode ficar da rodada anterior
inline void write_result(const CaseResult& r, const std::string& folder, const OutputOptions& o) {
    std::filesystem::create_directories(folder);
    auto f = open_out(folder + "/resultado.csv");
    f << "nivel,id,grupo,medida,valor,erro_padrao,notional_brl\n";
    for (const auto& x : r.rows) f << x.level << ',' << x.id << ',' << x.group << ',' << x.measure << ',' << full(x.value) << ',' << (x.std_error ? full(*x.std_error) : "") << ',' << full(x.notional) << '\n';
    const bool books = std::any_of(r.profiles.begin(), r.profiles.end(), [](const auto& x) { return x.level == "total"; });
    for (const auto& [name, yes] : {std::pair{"/perfis.csv", o.profiles}, {"/perfis_carteira.csv", o.profiles && books}, {"/perfis_diarios.csv", o.profiles && o.daily}})
        if (!yes) std::filesystem::remove(folder + name);
    if (!o.profiles) return;
    auto p = open_out(folder + "/perfis.csv");
    p << "netting_set,data,medida,valor\n";
    for (const auto& x : r.profiles)
        if (x.level == "netting_set") p << x.id << ',' << iso(x.day) << ',' << x.measure << ',' << full(x.value) << '\n';
    if (books) {
        auto b = open_out(folder + "/perfis_carteira.csv");
        b << "nivel,id,data,medida,valor\n";
        for (const auto& x : r.profiles)
            if (x.level != "netting_set") b << x.level << ',' << x.id << ',' << iso(x.day) << ',' << x.measure << ',' << full(x.value) << '\n';
    }
    if (o.daily) write_daily(r, folder);
}

inline void clear_sensitivities(const std::string& folder) {
    for (const char* f : {"/sensibilidades.csv", "/sensibilidades_carteira.csv"}) std::filesystem::remove(folder + f);
}
// As derivadas de cada netting set e, com a pasta inteira calculada, as de cada carteira e do total. O VA da carteira é a soma
// dos netting sets, e a derivada dele também. Crédito: cada netting set é um fator, e só as referências (ref RATING) se somam.
inline void write_sensitivities(const CaseResult& r, const std::string& folder) {
    auto values = [](std::ofstream& s, const gmc::Vas& v) {
        for (double x : v) s << ',' << full(x);
        s << '\n';
    };
    auto s = open_out(folder + "/sensibilidades.csv");
    s << "netting_set,tipo,fator,faixa,anos,cva,dva,fva,colva,mva\n";
    for (const auto& [id, x] : r.sens) s << id << ',' << x.kind << ',' << x.factor << ',' << x.bucket << ',' << num(x.tenor), values(s, x.value);

    const std::string file = folder + "/sensibilidades_carteira.csv";
    std::map<std::string, std::string> book;
    std::vector<std::pair<std::string, std::string>> groups;  // nível, id
    for (const auto& x : r.rows) {
        if (x.level == "netting_set") book[x.id] = x.group;
        if ((x.level == "carteira" || x.level == "total") && x.measure == "mtm") groups.emplace_back(x.level, x.id);
    }
    if (groups.empty()) {
        std::filesystem::remove(file);
        return;
    }
    std::map<std::string, std::size_t> rank;  // tipos na ordem em que aparecem
    for (const auto& [id, x] : r.sens) rank.emplace(x.kind, rank.size());
    auto g = open_out(file);
    g << "nivel,id,tipo,fator,faixa,anos,cva,dva,fva,colva,mva\n";
    for (const auto& [level, name] : groups) {
        std::map<std::tuple<std::size_t, std::string, std::size_t>, gmc::SensRow> sum;
        for (const auto& [id, x] : r.sens) {
            if (level == "carteira" && book.at(id) != name) continue;
            auto [it, fresh] = sum.try_emplace({rank.at(x.kind), x.factor, x.bucket}, x);
            if (fresh) continue;
            if (std::fabs(it->second.tenor - x.tenor) > 1e-9) throw std::runtime_error("sensibilidades: " + x.kind + " " + x.factor + ", faixa " + std::to_string(x.bucket) + ", com prazos diferentes entre netting sets");
            for (std::size_t q = 0; q < x.value.size(); ++q) it->second.value[q] += x.value[q];
        }
        for (const auto& [k, x] : sum) g << level << ',' << name << ',' << x.kind << ',' << x.factor << ',' << x.bucket << ',' << num(x.tenor), values(g, x.value);
    }
}

}  // namespace qf::xa::book_io
