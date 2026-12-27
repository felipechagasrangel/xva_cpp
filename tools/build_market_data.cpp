// Converte os arquivos brutos de data/raw/ numa série MENSAL limpa:
//
//   data/market_history.csv
//     date, PTAX, IPCA_IDX, CDI, PRE_<t>..., REAL_<t>..., USD_<t>...
//
// Fontes (baixadas por tools/fetch_market_data.ps1):
//   tesouro.csv     Tesouro Transparente: taxas diárias do Tesouro Direto
//   ust_<ano>.csv   US Treasury: par yields diários
//   bcb_ptax.json   SGS 1   (PTAX venda, BRL por USD)
//   bcb_ipca.json   SGS 433 (IPCA, variação % mensal)
//   bcb_cdi.json    SGS 12  (CDI, % ao dia)
//
// As aproximações estão documentadas em docs/conceitos/calibracao_e_medidas.md:
//   - curva pré = títulos prefixados (LTN zero; NTN-F pela duration) + CDI no overnight
//   - curva real = títulos IPCA+ (NTN-B Principal zero; NTN-B pela duration)
//   - cupom cambial = proxy pelo Treasury (par yield ~ zero), sem spread onshore
//   - prazo em anos = dias corridos / 365.25 (sem calendário de dias úteis)
//   - IPCA_IDX no fim do mês m = índice conhecido até o IPCA de m-1 (defasagem de divulgação)
//
// Uso:  build_market_data <pasta data/raw> <arquivo de saída>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

// ---- datas como número de dias (calendário civil, algoritmo de H. Hinnant) ----
long days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    const long era = (y >= 0 ? y : y - 399) / 400;
    const long yoe = y - era * 400;
    const long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

struct Date {
    int y = 0, m = 0, d = 0;
    long serial() const { return days_from_civil(y, m, d); }
    bool operator<(const Date& o) const { return serial() < o.serial(); }
    bool operator==(const Date& o) const { return serial() == o.serial(); }
    std::string iso() const {
        char b[16];
        std::snprintf(b, sizeof(b), "%04d-%02d-%02d", y, m, d);
        return b;
    }
};

std::vector<int> three_ints(const std::string& s) {
    std::vector<int> v;
    std::string cur;
    for (char c : s + "/") {
        if (c == '/') {
            if (cur.empty()) throw std::runtime_error("data invalida: " + s);
            v.push_back(std::stoi(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (v.size() != 3) throw std::runtime_error("data invalida: " + s);
    return v;
}
Date parse_dmy(const std::string& s) {  // dd/mm/yyyy
    const auto v = three_ints(s);
    return {v[2], v[1], v[0]};
}
Date parse_mdy(const std::string& s) {  // mm/dd/yyyy
    const auto v = three_ints(s);
    return {v[2], v[0], v[1]};
}
double years_between(const Date& a, const Date& b) { return static_cast<double>(b.serial() - a.serial()) / 365.25; }

double parse_br_number(std::string s) {  // "13,73" -> 13.73
    std::replace(s.begin(), s.end(), ',', '.');
    return std::stod(s);
}

std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("nao abriu " + path);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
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

// Série do SGS: [{"data":"dd/mm/yyyy","valor":"x"}, ...]
std::map<long, std::pair<Date, double>> load_sgs(const std::string& path) {
    const std::string js = read_file(path);
    const std::regex re("\"data\":\"([0-9/]+)\",\"valor\":\"([-0-9.]+)\"");
    std::map<long, std::pair<Date, double>> out;
    for (auto it = std::sregex_iterator(js.begin(), js.end(), re); it != std::sregex_iterator(); ++it) {
        const Date d = parse_dmy((*it)[1]);
        out[d.serial()] = {d, std::stod((*it)[2])};
    }
    if (out.empty()) throw std::runtime_error("serie vazia: " + path);
    return out;
}

// Último valor com data <= d.
template <class V>
const V& last_on_or_before(const std::map<long, V>& m, const Date& d) {
    auto it = m.upper_bound(d.serial());
    if (it == m.begin()) throw std::runtime_error("sem dado antes de " + d.iso());
    return std::prev(it)->second;
}

// Interpolação linear com extrapolação flat.
double interp(const std::vector<std::pair<double, double>>& pts, double t) {
    if (t <= pts.front().first) return pts.front().second;
    if (t >= pts.back().first) return pts.back().second;
    for (std::size_t i = 1; i < pts.size(); ++i)
        if (t <= pts[i].first) {
            const double w = (t - pts[i - 1].first) / (pts[i].first - pts[i - 1].first);
            return pts[i - 1].second * (1.0 - w) + pts[i].second * w;
        }
    return pts.back().second;
}

// Duration de Macaulay (anos) de um título com cupom semestral, taxa 252 exponencial.
double duration(double t_mat, double annual_coupon, double y) {
    const double c = std::pow(1.0 + annual_coupon, 0.5) - 1.0;  // cupom semestral equivalente
    double pv = 0.0, tpv = 0.0;
    for (double t = t_mat; t > 1e-6; t -= 0.5) {
        const double cf = (std::fabs(t - t_mat) < 1e-9 ? 1.0 + c : c) * std::pow(1.0 + y, -t);
        pv += cf;
        tpv += t * cf;
    }
    return tpv / pv;
}

struct Bond {
    std::string type;
    Date maturity;
    double rate;  // decimal
};

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::string raw = argc > 1 ? argv[1] : "data/raw";
        const std::string outp = argc > 2 ? argv[2] : "data/market_history.csv";

        // ---- Tesouro Direto ----------------------------------------------------
        std::map<long, std::pair<Date, std::vector<Bond>>> tesouro;
        {
            std::ifstream f(raw + "/tesouro.csv");
            if (!f) throw std::runtime_error("nao abriu tesouro.csv");
            std::string line;
            std::getline(f, line);  // cabeçalho
            while (std::getline(f, line)) {
                const auto c = split(line, ';');
                if (c.size() < 4 || c[3].empty()) continue;
                const std::string& type = c[0];
                if (type != "Tesouro Prefixado" && type != "Tesouro Prefixado com Juros Semestrais" &&
                    type != "Tesouro IPCA+" && type != "Tesouro IPCA+ com Juros Semestrais")
                    continue;
                const Date base = parse_dmy(c[2]);
                auto& slot = tesouro[base.serial()];
                slot.first = base;
                slot.second.push_back({type, parse_dmy(c[1]), parse_br_number(c[3]) / 100.0});
            }
        }

        // ---- Treasury ----------------------------------------------------------
        const std::vector<std::pair<std::string, double>> ust_cols = {
            {"3 Mo", 0.25}, {"6 Mo", 0.5}, {"1 Yr", 1.0}, {"2 Yr", 2.0}, {"3 Yr", 3.0}, {"5 Yr", 5.0}};
        std::map<long, std::pair<Date, std::vector<double>>> ust;
        for (int y = 2000; y <= 2100; ++y) {  // usa os anos que existirem
            std::ifstream f(raw + "/ust_" + std::to_string(y) + ".csv");
            if (!f) continue;
            std::string line;
            std::getline(f, line);
            const auto head = split(line, ',');
            std::vector<int> idx;
            for (const auto& [name, t] : ust_cols) {
                const auto it = std::find(head.begin(), head.end(), name);
                if (it == head.end()) throw std::runtime_error("coluna " + name + " ausente em ust_" + std::to_string(y));
                idx.push_back(static_cast<int>(it - head.begin()));
            }
            while (std::getline(f, line)) {
                const auto c = split(line, ',');
                if (c.size() < head.size()) continue;
                const Date d = parse_mdy(c[0]);
                std::vector<double> v;
                bool ok = true;
                for (int i : idx) {
                    if (c[i].empty()) ok = false;
                    else v.push_back(std::stod(c[i]) / 100.0);
                }
                if (ok) ust[d.serial()] = {d, v};
            }
        }

        const auto ptax = load_sgs(raw + "/bcb_ptax.json");
        const auto ipca = load_sgs(raw + "/bcb_ipca.json");
        const auto cdi = load_sgs(raw + "/bcb_cdi.json");

        // Número-índice do IPCA (base 100 antes do primeiro mês da série).
        // index_after[m] = nível depois de aplicar o IPCA do mês m.
        std::map<int, double> index_after;  // chave: y*12 + (m-1)
        int first_key = 0;
        {
            double lvl = 100.0;
            bool first = true;
            for (const auto& [s, dv] : ipca) {
                const int key = dv.first.y * 12 + (dv.first.m - 1);
                if (first) first_key = key, first = false;
                lvl *= 1.0 + dv.second / 100.0;
                index_after[key] = lvl;
            }
        }

        // ---- fins de mês: última data com Tesouro em cada mês --------------------
        std::map<int, Date> month_end;
        for (const auto& [s, v] : tesouro) {
            const Date& d = v.first;
            if (d.y < 2021 || (d.y == 2021 && d.m < 11)) continue;
            month_end[d.y * 12 + (d.m - 1)] = d;  // map ordenado: fica a última
        }

        const std::vector<double> pre_t = {0.25, 0.5, 1, 2, 3, 5, 10};
        const std::vector<double> real_t = {1, 2, 3, 5, 10};
        const std::vector<double> usd_t = {0.25, 0.5, 1, 2, 3, 5};

        std::ofstream out(outp);
        out << "# Serie mensal montada por tools/build_market_data a partir de fontes publicas\n"
               "# (Tesouro Direto, US Treasury, BCB/SGS). Taxas: PRE e REAL em 252 exponencial,\n"
               "# USD = cupom cambial (proxy Treasury) linear 360, CDI em 252 exponencial.\n"
               "# Ver docs/conceitos/calibracao_e_medidas.md para as aproximacoes.\n";
        out << "date,PTAX,IPCA_IDX,CDI";
        char buf[64];
        for (double t : pre_t) std::snprintf(buf, sizeof(buf), ",PRE_%g", t), out << buf;
        for (double t : real_t) std::snprintf(buf, sizeof(buf), ",REAL_%g", t), out << buf;
        for (double t : usd_t) std::snprintf(buf, sizeof(buf), ",USD_%g", t), out << buf;
        out << "\n";

        int rows = 0;
        for (const auto& [key, d] : month_end) {
            const auto& bonds = tesouro.at(d.serial()).second;
            std::vector<std::pair<double, double>> pre, real;
            const double cdi_a = std::pow(1.0 + last_on_or_before(cdi, d).second / 100.0, 252.0) - 1.0;
            pre.push_back({1.0 / 252.0, cdi_a});  // âncora overnight
            for (const Bond& b : bonds) {
                const double t = years_between(d, b.maturity);
                if (t < 1.0 / 52.0) continue;  // título vencendo: taxa sem sentido
                if (b.type == "Tesouro Prefixado") pre.push_back({t, b.rate});
                else if (b.type == "Tesouro Prefixado com Juros Semestrais") pre.push_back({duration(t, 0.10, b.rate), b.rate});
                else if (b.type == "Tesouro IPCA+") real.push_back({t, b.rate});
                else real.push_back({duration(t, 0.06, b.rate), b.rate});
            }
            std::sort(pre.begin(), pre.end());
            std::sort(real.begin(), real.end());
            if (real.empty()) continue;

            const auto& u = last_on_or_before(ust, d).second;
            std::vector<std::pair<double, double>> usd;
            for (std::size_t i = 0; i < ust_cols.size(); ++i) {
                const double t = ust_cols[i].second;
                const double z = 2.0 * std::log(1.0 + u[i] / 2.0);  // semestral -> contínua
                const double P = std::exp(-z * t);
                usd.push_back({t, (1.0 / P - 1.0) * 360.0 / (365.0 * t)});  // linear 360
            }

            // IPCA conhecido no fim do mês m: até o mês m-1
            const int known = key - 1;
            const double idx = known < first_key ? 100.0 : index_after.at(std::min(known, index_after.rbegin()->first));

            out << d.iso();
            std::snprintf(buf, sizeof(buf), ",%.4f,%.4f,%.6f", last_on_or_before(ptax, d).second, idx, cdi_a);
            out << buf;
            for (double t : pre_t) std::snprintf(buf, sizeof(buf), ",%.6f", interp(pre, t)), out << buf;
            for (double t : real_t) std::snprintf(buf, sizeof(buf), ",%.6f", interp(real, t)), out << buf;
            for (std::size_t i = 0; i < usd.size(); ++i) std::snprintf(buf, sizeof(buf), ",%.6f", usd[i].second), out << buf;
            out << "\n";
            ++rows;
        }
        std::printf("%d meses gravados em %s\n", rows, outp.c_str());
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "erro: %s\n", e.what());
        return 1;
    }
}
