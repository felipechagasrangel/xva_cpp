#pragma once
// =============================================================================
//  Dados de mercado: série histórica (CSV) -> Market
// =============================================================================
//
//  History        tabela data x colunas, lida de data/market_history.csv
//  Layout         diz quais colunas formam cada fator de risco
//  market_from_history(h, linha, layout)
//                 o ESTADO do mercado naquela data (curvas, spots). A
//                 DINÂMICA (a, sigma, vols, correlações) vem da calibração:
//                 histórica (calibration.hpp: estimate_historical) ou
//                 implícita (calibrate_hw_implied, bootstrap_fx_vol).
//  load_implied_quotes(arquivo)
//                 vols implícitas (formato em data/implied_vols_ilustrativo.csv)

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "qf/xasset/market.hpp"

namespace qf::xa {

// ---- datas ------------------------------------------------------------------
inline long days_from_civil(int y, int m, int d) {  // algoritmo de H. Hinnant
    y -= m <= 2;
    const long era = (y >= 0 ? y : y - 399) / 400;
    const long yoe = y - era * 400;
    const long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

// "yyyy-mm-dd" -> dias
inline long iso_to_days(const std::string& s) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') throw std::invalid_argument("data ISO invalida: " + s);
    return days_from_civil(std::stoi(s.substr(0, 4)), std::stoi(s.substr(5, 2)), std::stoi(s.substr(8, 2)));
}

// ---- série histórica ----------------------------------------------------------
struct History {
    std::vector<std::string> dates;            // ISO
    std::vector<std::string> columns;          // sem a coluna de data
    std::vector<std::vector<double>> rows;     // rows[i][j] = coluna j na data i

    std::size_t size() const { return rows.size(); }
    std::size_t col(const std::string& name) const {
        for (std::size_t j = 0; j < columns.size(); ++j)
            if (columns[j] == name) return j;
        throw std::invalid_argument("History: coluna inexistente: " + name);
    }
    double at(std::size_t i, const std::string& name) const { return rows.at(i).at(col(name)); }
    // Anos entre a data i-1 e a data i
    double dt(std::size_t i) const {
        return static_cast<double>(iso_to_days(dates[i]) - iso_to_days(dates[i - 1])) / 365.25;
    }
};

inline std::vector<std::string> split_csv(const std::string& line, char sep = ',') {
    std::vector<std::string> out;
    std::string cur;
    for (char c : line) {
        if (c == sep) {
            out.push_back(cur);
            cur.clear();
        } else if (c != '\r' && c != '"') {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

// CSV com cabeçalho; linhas começando com '#' são comentários.
inline History load_history(const std::string& path) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error("load_history: nao abriu " + path);
    History h;
    std::string line;
    bool header = false;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        const auto c = split_csv(line);
        if (!header) {
            h.columns.assign(c.begin() + 1, c.end());
            header = true;
            continue;
        }
        if (c.size() != h.columns.size() + 1) throw std::runtime_error("load_history: linha com colunas faltando: " + line);
        h.dates.push_back(c[0]);
        std::vector<double> r;
        for (std::size_t j = 1; j < c.size(); ++j) r.push_back(std::stod(c[j]));
        h.rows.push_back(std::move(r));
    }
    if (h.rows.size() < 2) throw std::runtime_error("load_history: precisa de 2+ datas");
    return h;
}

// ---- layout: colunas -> fatores ------------------------------------------------
struct CurveColumns {
    std::string name;    // nome do fator ("DI")
    std::string prefix;  // prefixo das colunas ("PRE_" -> PRE_0.25, PRE_0.5, ...)
    std::vector<double> pillars;
    Compounding comp;
    std::string column(double t) const {
        char b[32];
        std::snprintf(b, sizeof(b), "%g", t);
        return prefix + b;
    }
};

struct SpotColumns {
    std::string name;    // "USDBRL"
    std::string column;  // "PTAX"
    int foreign;         // curva estrangeira (-1 = nenhuma)
};

struct Layout {
    std::vector<CurveColumns> curves;  // curves[0] = doméstica
    std::vector<SpotColumns> spots;
    std::size_t n_drivers() const { return curves.size() + spots.size(); }
};

// O layout de data/market_history.csv
inline Layout brl_layout() {
    Layout L;
    L.curves.push_back({"DI", "PRE_", {0.25, 0.5, 1, 2, 3, 5, 10}, Compounding::Exp252});
    L.curves.push_back({"IPCA", "REAL_", {1, 2, 3, 5, 10}, Compounding::Exp252});
    L.curves.push_back({"USD", "USD_", {0.25, 0.5, 1, 2, 3, 5}, Compounding::Linear360});
    L.spots.push_back({"USDBRL", "PTAX", 2});
    L.spots.push_back({"IPCAidx", "IPCA_IDX", 1});
    return L;
}

// Estado do mercado na linha `row`. A dinâmica fica com valores neutros
// (a = 0.1, sigma = 1%, vol = 10%, correlação identidade) até ser calibrada.
inline Market market_from_history(const History& h, std::size_t row, const Layout& L) {
    Market m;
    for (const auto& c : L.curves) {
        RateFactor r;
        r.name = c.name;
        r.pillars = c.pillars;
        r.comp = c.comp;
        for (double t : c.pillars) r.rates.push_back(h.at(row, c.column(t)));
        r.a = 0.10;
        r.sigma = 0.01;
        m.rates.push_back(std::move(r));
    }
    for (const auto& s : L.spots) {
        SpotFactor f;
        f.name = s.name;
        f.spot = h.at(row, s.column);
        f.vol = 0.10;
        f.foreign = s.foreign;
        m.spots.push_back(std::move(f));
    }
    const std::size_t d = m.n_drivers();
    m.corr.assign(d, std::vector<double>(d, 0.0));
    for (std::size_t i = 0; i < d; ++i) m.corr[i][i] = 1.0;
    return m;
}

// ---- vols implícitas --------------------------------------------------------
// Taxa: vol NORMAL (unidade de taxa por ano, 0.02 = 200 bp) ATM da taxa forward
//       contínua entre expiry e expiry + tenor (caplet / opção de IDI).
// Câmbio/spot: vol LOGNORMAL (Black) ATM-forward para o vencimento expiry.
struct RateVolQuote {
    std::string factor;
    double expiry, tenor, vol;
};
struct SpotVolQuote {
    std::string factor;
    double expiry, vol;
};
struct ImpliedQuotes {
    std::vector<RateVolQuote> rates;
    std::vector<SpotVolQuote> spots;
    std::vector<RateVolQuote> rates_of(const std::string& f) const {
        std::vector<RateVolQuote> r;
        for (const auto& q : rates)
            if (q.factor == f) r.push_back(q);
        return r;
    }
    std::vector<SpotVolQuote> spots_of(const std::string& f) const {
        std::vector<SpotVolQuote> r;
        for (const auto& q : spots)
            if (q.factor == f) r.push_back(q);
        return r;
    }
};

// Linhas: type,factor,expiry,tenor,vol   (type = RATE ou SPOT; tenor vazio para SPOT)
inline ImpliedQuotes load_implied_quotes(const std::string& path) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error("load_implied_quotes: nao abriu " + path);
    ImpliedQuotes q;
    std::string line;
    bool header = false;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        if (!header) {
            header = true;
            continue;
        }
        const auto c = split_csv(line);
        if (c.size() < 5) throw std::runtime_error("load_implied_quotes: linha invalida: " + line);
        if (c[0] == "RATE")
            q.rates.push_back({c[1], std::stod(c[2]), std::stod(c[3]), std::stod(c[4])});
        else if (c[0] == "SPOT")
            q.spots.push_back({c[1], std::stod(c[2]), std::stod(c[4])});
        else
            throw std::runtime_error("load_implied_quotes: tipo desconhecido: " + c[0]);
    }
    return q;
}

}  // namespace qf::xa
