#pragma once
// CARTEIRA EM VÁRIOS JOBS. Cada job calcula alguns netting sets inteiros e grava, em SAIDA/cenarios, o que não dá para somar
// depois a partir das médias. O agrupador confere que os jobs são da mesma rodada, que nenhum netting set falta ou se repete, e soma.
//
//   lote.csv               item,valor: o que tem de ser igual em todos os jobs (programa, hash da pasta, semente, cenários...)
//   indice.csv             ordem,netting_set,carteira,calculado,meses,hash_exposicao,hash_vas. Lista a pasta INTEIRA
//   dias.csv               dia_util,data
//   00001_exposicao.f32    float32 [mês][cenário]: max(V - C, 0) sem desconto, em reais; o mês m é o dia útil 21 m
//   00001_vas.f64          float64 [cenário][CVA, DVA, FVA, ColVA]
//
// O índice é gravado por último: sem ele, o job não terminou. Formato e uso: docs/integracao/distribuir.md

#include <cstdint>

#include "qf/xasset/book_io/group.hpp"

namespace qf::xa::book_io {

inline std::uint64_t fnv1a(const void* data, std::size_t bytes, std::uint64_t h = 14695981039346656037ull) {
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < bytes; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}
inline std::string hex(std::uint64_t h) {
    char b[20];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(h));
    return b;
}
// Todos os CSVs da pasta, menos os de comparação, que não mudam o cálculo
inline std::string folder_hash(const std::string& folder) {
    std::map<std::string, std::filesystem::path> files;
    for (const auto& f : std::filesystem::directory_iterator(folder))
        if (const std::string n = f.path().filename().string(); f.path().extension() == ".csv" && n.rfind("referencia", 0) != 0) files[n] = f.path();
    std::uint64_t h = fnv1a("", 0);
    for (const auto& [name, path] : files) {
        std::ifstream in(path, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), {});
        h = fnv1a(text.data(), text.size(), fnv1a(name.c_str(), name.size() + 1, h));
    }
    return hex(h);
}

struct JobSet {
    std::string id, book;
    bool done = false;
    std::size_t months = 0;
    std::string exposure_hash, vas_hash;
};
struct JobIndex {
    std::vector<std::pair<std::string, std::string>> lot;  // item, valor
    std::vector<JobSet> sets;
    std::vector<long> days;
    const std::string& at(const std::string& item) const {
        for (const auto& [k, v] : lot)
            if (k == item) return v;
        throw std::invalid_argument("lote.csv: falta " + item);
    }
};
inline std::string job_file(const std::string& out, std::size_t k, const char* what) {
    char b[24];
    std::snprintf(b, sizeof b, "%05zu_", k + 1);
    return out + "/cenarios/" + b + what;
}

// Apaga o que um job anterior deixou nesta saída. Só os arquivos que este programa grava
inline void clear_job(const std::string& out) {
    const std::filesystem::path at = out + "/cenarios";
    if (!std::filesystem::is_directory(at)) return;
    std::filesystem::remove(at / "indice.csv");
    std::vector<std::filesystem::path> old;
    for (const auto& f : std::filesystem::directory_iterator(at)) {
        const std::string n = f.path().filename().string();
        if (n == "lote.csv" || n == "dias.csv" || n.ends_with("_exposicao.f32") || n.ends_with("_vas.f64")) old.push_back(f.path());
    }
    for (const auto& f : old) std::filesystem::remove(f);
}
template <class T>
std::string write_raw(const std::string& path, const std::vector<T>& v) {
    auto f = open_out(path);
    f.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(T)));
    f.close();
    if (!f) throw std::runtime_error("nao consegui gravar " + path);
    return hex(fnv1a(v.data(), v.size() * sizeof(T)));
}
template <class T>
std::vector<T> read_raw(const std::string& path, std::size_t n, const std::string& hash) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error("falta o arquivo " + path);
    if (static_cast<std::uint64_t>(f.tellg()) != n * sizeof(T)) throw std::runtime_error(path + ": tamanho diferente do indice. Arquivo cortado?");
    std::vector<T> v(n);
    f.seekg(0);
    f.read(reinterpret_cast<char*>(v.data()), static_cast<std::streamsize>(n * sizeof(T)));
    if (!f || hex(fnv1a(v.data(), n * sizeof(T))) != hash) throw std::runtime_error(path + ": o conteudo nao e o que o job gravou");
    return v;
}
inline void save_scenarios(const std::string& out, std::size_t k, const SetResult& s, JobSet& j) {
    std::filesystem::create_directories(out + "/cenarios");
    j.done = true, j.months = s.exposure.size() / s.paths.size();
    j.exposure_hash = write_raw(job_file(out, k, "exposicao.f32"), s.exposure);
    j.vas_hash = write_raw(job_file(out, k, "vas.f64"), s.paths);
}
inline void save_index(const std::string& out, const JobIndex& x) {
    std::filesystem::create_directories(out + "/cenarios");  // um job sem netting sets ainda nao a criou
    auto lot = open_out(out + "/cenarios/lote.csv");
    lot << "item,valor\n";
    for (const auto& [k, v] : x.lot) lot << k << ',' << v << '\n';
    auto days = open_out(out + "/cenarios/dias.csv");
    days << "dia_util,data\n";
    for (std::size_t d = 0; d < x.days.size(); ++d) days << d << ',' << iso(x.days[d]) << '\n';
    lot.close(), days.close();
    auto f = open_out(out + "/cenarios/indice.csv");
    f << "ordem,netting_set,carteira,calculado,meses,hash_exposicao,hash_vas\n";
    for (std::size_t k = 0; k < x.sets.size(); ++k) {
        const JobSet& s = x.sets[k];
        f << k + 1 << ',' << s.id << ',' << s.book << ',' << (s.done ? "sim" : "nao") << ',' << s.months << ',' << s.exposure_hash << ',' << s.vas_hash << '\n';
    }
}
inline void stop_on(const Issues& issues, const std::string& folder) {
    for (const Issue& i : issues.all())
        if (i.error) throw std::runtime_error(folder + ": " + str(i));
}
inline JobIndex load_index(const std::string& out) {
    const std::string at = out + "/cenarios";
    if (!std::filesystem::exists(at + "/indice.csv")) throw std::runtime_error(out + ": sem cenarios/indice.csv. O job nao terminou, ou rodou sem --por-cenario");
    Issues issues;
    Table lot, days, sets;
    read_table(lot, at, "lote.csv", {"item", "valor"}, {}, true, issues);
    read_table(days, at, "dias.csv", {"dia_util", "data"}, {}, true, issues);
    read_table(sets, at, "indice.csv", {"ordem", "netting_set", "carteira", "calculado", "meses", "hash_exposicao", "hash_vas"}, {}, true, issues);
    stop_on(issues, at);
    JobIndex x;
    for (const Row& r : lot.rows) x.lot.emplace_back(r.need("item"), r.need("valor"));
    for (const Row& r : days.rows) x.days.push_back(r.day("data"));
    for (const Row& r : sets.rows)
        x.sets.push_back({r.need("netting_set"), r.need("carteira"), r.flag("calculado", false), static_cast<std::size_t>(r.number("meses")), r.text("hash_exposicao"), r.text("hash_vas")});
    return x;
}

// Junta os jobs. As sensibilidades são por netting set: basta pô-las na ordem da pasta. `sens`: as linhas, vazio se não foram calculadas
inline CaseResult merge_jobs(const std::vector<std::string>& jobs) {
    if (jobs.empty()) throw std::invalid_argument("nenhum job");
    std::vector<JobIndex> index;
    for (const auto& j : jobs) index.push_back(load_index(j));
    const JobIndex& first = index[0];
    std::vector<std::size_t> owner(first.sets.size(), jobs.size());
    CaseResult out;
    std::vector<long> days;
    for (std::size_t j = 0; j < jobs.size(); ++j) {
        const JobIndex& x = index[j];
        for (const auto& [k, v] : first.lot)
            if (x.at(k) != v) throw std::invalid_argument(jobs[j] + ": '" + k + "' e " + x.at(k) + ", e em " + jobs[0] + " e " + v + ". Nao sao da mesma rodada");
        if (x.sets.size() != first.sets.size()) throw std::invalid_argument(jobs[j] + ": a lista de netting sets e outra");
        for (std::size_t k = 0; k < x.sets.size(); ++k) {
            if (x.sets[k].id != first.sets[k].id || x.sets[k].book != first.sets[k].book) throw std::invalid_argument(jobs[j] + ": a lista de netting sets e outra");
            if (!x.sets[k].done) continue;
            if (owner[k] != jobs.size()) throw std::invalid_argument("netting set " + x.sets[k].id + " repetido: esta em " + jobs[owner[k]] + " e em " + jobs[j]);
            owner[k] = j;
        }
        if (x.days.size() > days.size()) days = x.days;
    }
    std::string missing;
    for (std::size_t k = 0; k < owner.size(); ++k)
        if (owner[k] == jobs.size()) missing += (missing.empty() ? "" : ", ") + first.sets[k].id;
    if (!missing.empty()) throw std::invalid_argument("faltam netting sets: " + missing);

    std::map<std::string, SetResult> part;
    std::map<std::string, std::vector<gmc::SensRow>> sens;
    std::map<long, int> bd;
    for (std::size_t d = 0; d < days.size(); ++d) bd[days[d]] = static_cast<int>(d);
    const bool with_sens = first.at("sensibilidades") == "sim";
    for (std::size_t j = 0; j < jobs.size(); ++j) {
        Issues issues;
        Table res, prof;
        read_table(res, jobs[j], "resultado.csv", {"nivel", "id", "grupo", "medida", "valor", "erro_padrao", "notional_brl"}, {}, true, issues);
        read_table(prof, jobs[j], "perfis.csv", {"netting_set", "data", "medida", "valor"}, {}, true, issues);
        stop_on(issues, jobs[j]);
        for (const Row& r : res.rows) {
            const std::string &level = r.need("nivel"), &id = r.need("id"), &m = r.need("medida");
            const double v = r.number("valor"), size = r.number("notional_brl");
            if (level == "trade" || level == "perna") {
                if (j == 0) out.rows.push_back({level, id, r.text("grupo"), m, v, {}, size});  // todo job grava o MtM da pasta inteira
            } else if (level == "netting_set") {
                SetResult& s = part[id];
                s.id = id, s.book = r.text("grupo"), s.notional = size;
                if (m == "mtm") s.mtm = v;
                else if (m == "fca") s.fca = v;
                else if (m == "fba") s.fba = v;
                else s.v.at(static_cast<std::size_t>(std::find(gmc::kVaNames.begin(), gmc::kVaNames.end(), m) - gmc::kVaNames.begin())) = v;
            }
        }
        for (const Row& r : prof.rows) {
            SetResult& s = part[r.need("netting_set")];
            const std::string& m = r.need("medida");
            if (m == "pfe") s.pfe.emplace_back(bd.at(r.day("data")), r.number("valor"));
            else (m == "epe" ? s.epe : s.ene).push_back(r.number("valor"));
        }
        if (!with_sens) continue;
        if (!std::filesystem::exists(jobs[j] + "/sensibilidades.csv")) throw std::runtime_error(jobs[j] + ": falta sensibilidades.csv");
        Table table;
        read_table(table, jobs[j], "sensibilidades.csv", {"netting_set", "tipo", "fator", "faixa", "anos", "cva", "dva", "fva", "colva", "mva"}, {}, true, issues);
        stop_on(issues, jobs[j]);
        for (const Row& r : table.rows) {
            gmc::SensRow x{r.need("tipo"), r.need("fator"), static_cast<std::size_t>(r.number("faixa")), r.number("anos"), {}};
            for (std::size_t q = 0; q < x.value.size(); ++q) x.value[q] = r.number(gmc::kVaNames[q]);
            sens[r.need("netting_set")].push_back(std::move(x));
        }
    }
    const auto paths = static_cast<std::size_t>(parse_number(first.at("cenarios")));
    Grouper g(parse_number(first.at("quantil_pfe")), first.at("antitetico") == "sim", [&](int d) { return days.at(static_cast<std::size_t>(d)); });
    for (std::size_t k = 0; k < first.sets.size(); ++k) {  // um de cada vez na memória
        const JobSet& w = index[owner[k]].sets[k];
        const auto it = part.find(w.id);
        if (it == part.end()) throw std::runtime_error(jobs[owner[k]] + ": resultado.csv sem o netting set " + w.id);
        SetResult& s = it->second;
        s.exposure = read_raw<float>(job_file(jobs[owner[k]], k, "exposicao.f32"), w.months * paths, w.exposure_hash);
        s.paths = read_raw<std::array<double, 4>>(job_file(jobs[owner[k]], k, "vas.f64"), paths, w.vas_hash);
        g.add(s, out);
        part.erase(it);
        for (auto& x : sens[w.id]) out.sens.emplace_back(w.id, std::move(x));
    }
    g.finish(out);
    return out;
}

}  // namespace qf::xa::book_io
