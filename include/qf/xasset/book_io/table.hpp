#pragma once
// TABELAS E PROBLEMAS. Lê um CSV pelo nome das colunas e junta todos os problemas, em vez de parar no primeiro.
// Cada problema diz o arquivo, a linha, o que está errado e, quando dá para saber, como consertar.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "qf/xasset/book_io/calendar.hpp"

namespace qf::xa::book_io {

struct Issue {
    bool error = true;  // false: aviso, o cálculo continua
    std::string file;
    int line = 0;  // 0: o arquivo inteiro
    std::string text;
};
class Issues {
public:
    void error(const std::string& file, int line, const std::string& text) { all_.push_back({true, file, line, text}); }
    void warn(const std::string& file, int line, const std::string& text) { all_.push_back({false, file, line, text}); }
    std::size_t errors() const { return static_cast<std::size_t>(std::count_if(all_.begin(), all_.end(), [](const Issue& i) { return i.error; })); }
    std::size_t warnings() const { return all_.size() - errors(); }
    const std::vector<Issue>& all() const { return all_; }
    // Roda f; uma exceção vira erro naquela linha. Devolve se deu certo
    template <class F>
    bool guard(const std::string& file, int line, F&& f) {
        try {
            f();
            return true;
        } catch (const std::exception& e) {
            error(file, line, e.what());
            return false;
        }
    }

private:
    std::vector<Issue> all_;
};
inline std::string str(const Issue& i) { return std::string(i.error ? "ERRO  " : "AVISO ") + i.file + (i.line ? ":" + std::to_string(i.line) : "") + "  " + i.text; }

inline std::string num(double x) {
    char b[40];
    std::snprintf(b, sizeof b, "%.10g", x);
    return b;
}
inline double parse_number(const std::string& s) {
    std::size_t used = 0;
    double v = 0.0;
    try {
        v = std::stod(s, &used);
    } catch (const std::exception&) {
        used = std::string::npos;
    }
    if (used == s.size() && std::isfinite(v)) return v;
    std::string hint;
    if (s.find('%') != std::string::npos) hint = ": tire o % e divida por 100";
    else if (std::count(s.begin(), s.end(), '.') > 1 || s.find(',') != std::string::npos) hint = ": use ponto so para os decimais, sem separador de milhar";
    throw std::invalid_argument("numero invalido '" + s + "'" + hint);
}

struct Row {
    const std::map<std::string, std::size_t>* columns = nullptr;
    std::vector<std::string> cells;
    int line = 0;

    const std::string& text(const std::string& c) const {
        static const std::string none;
        const auto it = columns->find(c);
        return it == columns->end() ? none : cells[it->second];
    }
    bool has(const std::string& c) const { return !text(c).empty(); }
    const std::string& need(const std::string& c) const {
        if (!has(c)) throw std::invalid_argument("falta preencher '" + c + "'");
        return text(c);
    }
    double number(const std::string& c) const {
        need(c);
        try {
            return parse_number(text(c));
        } catch (const std::exception& e) {
            throw std::invalid_argument("coluna '" + c + "': " + e.what());
        }
    }
    double number(const std::string& c, double missing) const { return has(c) ? number(c) : missing; }
    double positive(const std::string& c) const {
        const double v = number(c);
        if (!(v > 0.0)) throw std::invalid_argument("coluna '" + c + "': precisa ser maior que zero, e veio " + text(c));
        return v;
    }
    long day(const std::string& c) const {
        need(c);
        try {
            return parse_day(text(c));
        } catch (const std::exception& e) {
            throw std::invalid_argument("coluna '" + c + "': " + e.what());
        }
    }
    bool flag(const std::string& c, bool missing) const {
        const std::string& s = text(c);
        if (s.empty()) return missing;
        if (s != "sim" && s != "nao") throw std::invalid_argument("coluna '" + c + "': escreva sim ou nao, e veio '" + s + "'");
        return s == "sim";
    }
    // Um dos valores permitidos
    const std::string& one_of(const std::string& c, const std::vector<std::string>& allowed) const {
        const std::string& s = need(c);
        if (std::find(allowed.begin(), allowed.end(), s) != allowed.end()) return s;
        std::string list;
        for (const auto& a : allowed) list += (list.empty() ? "" : ", ") + a;
        throw std::invalid_argument("coluna '" + c + "': '" + s + "' nao existe. Use " + list);
    }
};

struct Table {
    std::string file;  // só o nome, para as mensagens
    std::map<std::string, std::size_t> columns;
    std::vector<Row> rows;
    bool present = false;

    Table() = default;
    Table(const Table&) = delete;  // as linhas apontam para `columns`
    Table& operator=(const Table&) = delete;
};

// `required` precisam existir no cabeçalho; `optional` podem faltar; qualquer outra é erro (quase sempre nome digitado errado)
inline void read_table(Table& t, const std::string& folder, const std::string& file, const std::vector<std::string>& required, const std::vector<std::string>& optional,
                       bool must_exist, Issues& issues) {
    t.file = file;
    std::ifstream in(folder + "/" + file, std::ios::binary);
    if (!in) {
        if (must_exist) issues.error(file, 0, "arquivo obrigatorio que nao existe na pasta");
        return;
    }
    t.present = true;
    std::string line;
    bool header = false;
    for (int n = 1; std::getline(in, line); ++n) {
        if (n == 1 && line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3);  // o Excel põe esta marca no começo
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#' || line.find_first_not_of(", \t") == std::string::npos) continue;
        std::vector<std::string> cells(1);
        for (char c : line) {
            if (c == ',') cells.emplace_back();
            else if (c != '"') cells.back() += c;
        }
        for (auto& c : cells) {
            const auto a = c.find_first_not_of(" \t"), b = c.find_last_not_of(" \t");
            c = a == std::string::npos ? "" : c.substr(a, b - a + 1);
        }
        if (!header) {
            header = true;
            if (cells.size() == 1 && line.find(';') != std::string::npos) {
                issues.error(file, n, "separado por ponto e virgula: use virgula entre as colunas e ponto nos decimais");
                return;
            }
            for (std::size_t i = 0; i < cells.size(); ++i) {
                const std::string& c = cells[i];
                const bool known = std::find(required.begin(), required.end(), c) != required.end() || std::find(optional.begin(), optional.end(), c) != optional.end();
                if (!known) issues.error(file, n, "coluna desconhecida '" + c + "'");
                else if (!t.columns.emplace(c, i).second) issues.error(file, n, "coluna repetida '" + c + "'");
            }
            for (const auto& c : required)
                if (!t.columns.count(c)) issues.error(file, n, "falta a coluna '" + c + "'");
            if (std::any_of(required.begin(), required.end(), [&](const auto& c) { return !t.columns.count(c); })) return;
            t.rows.reserve(64);
            continue;
        }
        const std::size_t want = std::max_element(t.columns.begin(), t.columns.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->second + 1;
        if (cells.size() < want || (cells.size() > want && std::any_of(cells.begin() + static_cast<std::ptrdiff_t>(want), cells.end(), [](const auto& c) { return !c.empty(); }))) {
            issues.error(file, n, "a linha tem " + std::to_string(cells.size()) + " colunas, e o cabecalho " + std::to_string(want) + (cells.size() > want ? " (numero com virgula decimal?)" : ""));
            continue;
        }
        t.rows.push_back({&t.columns, std::move(cells), n});
    }
    if (!header) issues.error(file, 0, "arquivo vazio");
}

}  // namespace qf::xa::book_io
