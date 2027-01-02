#pragma once
// COMPARAÇÃO com os números do sistema de referência: referencia.csv e, se houver, referencia_perfis.csv.
//
//   referencia.csv          nivel,id,medida,valor[,erro_padrao]     as mesmas chaves de resultado.csv
//   referencia_perfis.csv   netting_set,data,medida,valor           medida: epe, ene, pfe
//   referencia_perfis_carteira.csv   nivel,id,data,medida,valor     nivel: carteira, total
//
// QUANDO DUAS CONTAS SÃO IGUAIS
//   mtm        não tem ruído de Monte Carlo: |diferença| <= tolerância em bp do notional do trade (ou soma, no netting set)
//   VAs        têm ruído dos dois lados: |diferença| <= sigmas x raiz(ep^2 + ep_ref^2) + pct x |referência|
//   perfis     |diferença| <= pct x o maior valor do perfil
// A referência pode ser parcial: o que só existe aqui é contado (sem_referencia), e não é falha. O contrário (falta_aqui) é.
// Níveis que a rodada não calculou (--so-mtm) ficam de fora, com aviso.
// A PISTA diz a que erro comum a diferença se parece (sinal, porcentagem, bp). É um palpite, não um diagnóstico.

#include "qf/xasset/book_io/table.hpp"

namespace qf::xa::book_io {

struct Tolerances {
    double mtm_bp = 0.5, va_pct = 2.0, sigmas = 3.0, profile_pct = 5.0;
};
struct Difference {
    std::string level, id, group, measure;
    double value = 0.0, reference = 0.0, limit = 0.0, notional = 0.0;
    std::string status, hint;  // status: ok, fora, falta_aqui, sem_referencia
    double gap() const { return value - reference; }
};
struct Comparison {
    std::vector<Difference> rows;
    std::size_t count(const std::string& s) const { return static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(), [&](const auto& r) { return r.status == s; })); }
};

inline std::string guess(double value, double reference) {
    if (value == 0.0 || reference == 0.0) return value == reference ? "" : value == 0.0 ? "aqui deu zero" : "la deu zero";
    const double r = value / reference;
    auto near = [&](double x) { return std::fabs(r / x - 1.0) < 0.02; };
    if (near(-1.0)) return "sinal trocado";
    for (double k : {100.0, 1e4, 1000.0, 1e6}) {
        for (double s : {1.0, -1.0})
            if (near(s * k) || near(s / k)) return "fator " + num(k) + (s < 0.0 ? " e sinal trocado" : "") + (k == 100.0 ? " (porcentagem?)" : k == 1e4 ? " (bp?)" : " (milhares ou milhoes?)");
    }
    return "";
}

// Perfis dos netting sets ou, com `books`, das carteiras e do total
inline void compare_profiles(Comparison& o, const std::string& result, const std::string& reference, bool books, const Tolerances& tol, Issues& issues) {
    const std::string file = books ? "perfis_carteira.csv" : "perfis.csv";
    const std::vector<std::string> columns = books ? std::vector<std::string>{"nivel", "id", "data", "medida", "valor"} : std::vector<std::string>{"netting_set", "data", "medida", "valor"};
    auto key = [&](const Row& r) { return (books ? r.one_of("nivel", {"carteira", "total"}) + " " + r.need("id") : r.need("netting_set")) + "|" + r.one_of("medida", {"epe", "ene", "pfe"}); };
    Table pa, pb;
    read_table(pb, reference, "referencia_" + file, columns, {}, false, issues);
    if (!pb.present) return;
    read_table(pa, result, file, columns, {}, false, issues);
    if (!pa.present) {
        issues.warn(pb.file, 0, "nao foi comparado: esta rodada nao calculou os perfis");
        return;
    }
    if (issues.errors()) return;
    std::map<std::string, std::map<long, double>> x, y;
    for (const Row& r : pa.rows) x[key(r)][r.day("data")] = r.number("valor");
    for (const Row& r : pb.rows)
        issues.guard(pb.file, r.line, [&] { y[key(r)][r.day("data")] = r.number("valor"); });
    for (const auto& [k, ref] : y) {  // a pior data de cada perfil. Datas que não são as nossas: reta entre as vizinhas
        Difference d;
        d.level = books ? "perfil_carteira" : "perfil", d.id = k.substr(0, k.find('|')), d.measure = k.substr(k.find('|') + 1);
        const auto it = x.find(k);
        if (it == x.end()) {
            d.status = "falta_aqui";
            o.rows.push_back(std::move(d));
            continue;
        }
        const auto& own = it->second;
        double top = 0.0, worst = -1.0;
        for (const auto& [day, v] : ref) top = std::max(top, std::fabs(v));
        for (const auto& [day, v] : ref) {
            const auto hi = own.lower_bound(day);
            if (hi == own.end() || (hi == own.begin() && hi->first != day)) continue;  // fora do nosso perfil
            const double mine = hi->first == day ? hi->second : [&] {
                const auto lo = std::prev(hi);
                return lo->second + (hi->second - lo->second) * static_cast<double>(day - lo->first) / static_cast<double>(hi->first - lo->first);
            }();
            if (std::fabs(mine - v) > worst) worst = std::fabs(mine - v), d.value = mine, d.reference = v, d.group = iso(day);
        }
        d.limit = 0.01 * tol.profile_pct * top;
        d.status = worst < 0.0 ? "falta_aqui" : worst <= d.limit ? "ok" : "fora";
        if (d.status == "fora") d.hint = guess(d.value, d.reference);
        o.rows.push_back(std::move(d));
    }
}

inline Comparison compare(const std::string& result, const std::string& reference, const Tolerances& tol, Issues& issues) {
    Comparison o;
    Table a, b;
    read_table(a, result, "resultado.csv", {"nivel", "id", "grupo", "medida", "valor", "erro_padrao", "notional_brl"}, {}, true, issues);
    read_table(b, reference, "referencia.csv", {"nivel", "id", "medida", "valor"}, {"erro_padrao"}, true, issues);
    if (issues.errors()) return o;
    std::map<std::string, const Row*> ours;
    std::map<std::string, bool> matched;
    auto key = [](const Row& r) { return r.need("nivel") + "|" + r.need("id") + "|" + r.need("medida"); };
    std::map<std::string, bool> calculated;  // níveis que esta rodada calculou
    for (const Row& r : a.rows) ours[key(r)] = &r, calculated[r.text("nivel")] = true;
    std::size_t skipped = 0;
    static const std::vector<std::string> levels{"trade", "perna", "netting_set", "carteira", "total"}, measures{"mtm", "cva", "dva", "fca", "fba", "fva", "colva", "mva"};
    std::map<std::string, bool> covered;  // nível e medida que a referência traz
    for (const Row& r : b.rows)
        issues.guard(b.file, r.line, [&] {
            Difference d;
            d.level = r.one_of("nivel", levels), d.measure = r.one_of("medida", measures), d.id = r.need("id"), d.reference = r.number("valor");
            const std::string k = key(r);
            if (!matched.emplace(k, true).second) throw std::invalid_argument("linha repetida: " + d.level + " " + d.id + " " + d.measure);
            if (!calculated.count(d.level) && d.level != "trade" && d.level != "perna") return void(++skipped);
            covered[d.level + "|" + d.measure] = true;
            const auto it = ours.find(k);
            if (it == ours.end()) {
                d.status = "falta_aqui";
            } else {
                const Row& q = *it->second;
                d.group = q.text("grupo"), d.value = q.number("valor"), d.notional = q.number("notional_brl");
                const double noise = std::hypot(q.number("erro_padrao", 0.0), r.number("erro_padrao", 0.0));
                d.limit = d.measure == "mtm" ? 1e-4 * tol.mtm_bp * d.notional : tol.sigmas * noise + 0.01 * tol.va_pct * std::fabs(d.reference);
                d.status = std::fabs(d.gap()) <= d.limit ? "ok" : "fora";
                if (d.status == "fora") d.hint = guess(d.value, d.reference);
            }
            o.rows.push_back(std::move(d));
        });
    for (const Row& r : a.rows)
        if (covered.count(r.text("nivel") + "|" + r.text("medida")) && !matched.count(key(r)))
            o.rows.push_back({r.text("nivel"), r.text("id"), r.text("grupo"), r.text("medida"), r.number("valor"), 0.0, 0.0, r.number("notional_brl"), "sem_referencia", ""});
    if (skipped) issues.warn(b.file, 0, std::to_string(skipped) + " linhas de netting set, carteira ou total nao foram comparadas: esta rodada so calculou o MtM dos trades");

    compare_profiles(o, result, reference, false, tol, issues);
    compare_profiles(o, result, reference, true, tol, issues);
    return o;
}

// Resumo por nível, grupo e medida. `ratio`: se todos os que estão fora têm a mesma razão aqui/lá, o erro é um só
struct GroupSummary {
    std::string level, group, measure;
    std::size_t n = 0, ok = 0, out = 0, missing = 0, alone = 0;  // missing: falta aqui; alone: sem referência
    const Difference* worst = nullptr;
    std::optional<double> ratio;
};
inline std::vector<GroupSummary> summarize(const Comparison& c) {
    std::map<std::string, GroupSummary> m;
    std::map<std::string, std::vector<double>> ratios;
    for (const auto& r : c.rows) {
        const bool by_group = r.level == "trade" || r.level == "perna";
        const std::string g = by_group ? r.group : "", k = r.level + "|" + g + "|" + r.measure;
        GroupSummary& s = m[k];
        s.level = r.level, s.group = g, s.measure = r.measure, ++s.n;
        if (r.status == "ok") ++s.ok;
        else if (r.status != "fora") ++(r.status == "falta_aqui" ? s.missing : s.alone);
        else {
            ++s.out;
            if (r.reference != 0.0) ratios[k].push_back(r.value / r.reference);
        }
        auto badness = [](const Difference& d) { return std::fabs(d.gap()) / std::max(d.limit, 1e-12); };
        if (r.status == "fora" && (!s.worst || badness(r) > badness(*s.worst))) s.worst = &r;
    }
    std::vector<GroupSummary> out;
    for (auto& [k, s] : m) {
        auto& v = ratios[k];
        std::sort(v.begin(), v.end());
        if (v.size() >= 3 && v.size() == s.out && std::fabs(v.back() - v.front()) < 0.01 * std::fabs(v[v.size() / 2])) s.ratio = v[v.size() / 2];
        out.push_back(s);
    }
    return out;
}

}  // namespace qf::xa::book_io
