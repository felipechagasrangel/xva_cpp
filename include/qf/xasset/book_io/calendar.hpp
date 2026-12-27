#pragma once
// DIAS ÚTEIS. A pasta da carteira traz datas; o motor conta dias úteis (252/ano). A conversão é feita aqui e em mais nenhum lugar.
// Mesma regra de tools/calendario.py: bd(a, b) conta os dias úteis em [a, b).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace qf::xa::book_io {

inline long make_day(int y, int m, int d) {
    using namespace std::chrono;
    return static_cast<long>(sys_days{year{y} / m / d}.time_since_epoch().count());
}
inline std::string iso(long day) {
    using namespace std::chrono;
    const year_month_day q{sys_days{days{day}}};
    char o[32];
    std::snprintf(o, sizeof o, "%04d-%02u-%02u", int(q.year()), unsigned(q.month()), unsigned(q.day()));
    return o;
}
inline long parse_day(const std::string& s) {
    using namespace std::chrono;
    bool ok = s.size() == 10 && s[4] == '-' && s[7] == '-';
    for (std::size_t i = 0; ok && i < 10; ++i) ok = i == 4 || i == 7 || (s[i] >= '0' && s[i] <= '9');
    if (!ok) throw std::invalid_argument("data '" + s + "' fora do formato AAAA-MM-DD" + (s.find('/') != std::string::npos ? " (dia/mes/ano precisa ser convertido)" : ""));
    const year_month_day q = year{std::stoi(s.substr(0, 4))} / std::stoi(s.substr(5, 2)) / std::stoi(s.substr(8, 2));
    if (!q.ok()) throw std::invalid_argument("data '" + s + "' nao existe");
    return static_cast<long>(sys_days{q}.time_since_epoch().count());
}

class BusinessCalendar {
public:
    explicit BusinessCalendar(const std::set<long>& holidays) : first_(make_day(kFirst, 1, 1)), last_(make_day(kLast, 12, 31)) {
        for (long d = first_; d <= last_; ++d)
            if (weekday(d) < 5 && !holidays.count(d)) days_.push_back(d);
    }
    // Feriados nacionais do Brasil, incluindo carnaval, sexta-feira santa e Corpus Christi
    static BusinessCalendar national() {
        std::set<long> h;
        for (int y = kFirst; y <= kLast; ++y) {
            for (auto [m, d] : {std::pair{1, 1}, {4, 21}, {5, 1}, {9, 7}, {10, 12}, {11, 2}, {11, 15}, {12, 25}}) h.insert(make_day(y, m, d));
            for (int k : {-48, -47, -2, 60}) h.insert(easter(y) + k);
            if (y >= 2024) h.insert(make_day(y, 11, 20));
        }
        return BusinessCalendar(h);
    }
    bool is_business(long d) const { return std::binary_search(days_.begin(), days_.end(), check(d)); }
    long adjust(long d) const {  // o próprio dia, ou o próximo dia útil
        const auto it = std::lower_bound(days_.begin(), days_.end(), check(d));
        if (it == days_.end()) throw std::invalid_argument("data depois do fim do calendario");
        return *it;
    }
    int between(long a, long b) const { return static_cast<int>(rank(b) - rank(a)); }  // dias úteis em [a, b); negativo se b < a
    long add(long d, int n) const { return days_.at(static_cast<std::size_t>(rank(d) + n)); }

private:
    static constexpr int kFirst = 2000, kLast = 2099;
    static int weekday(long d) { return static_cast<int>(((d + 3) % 7 + 7) % 7); }  // 0 = segunda
    static long easter(int y) {
        const int a = y % 19, b = y / 100, c = y % 100, d = b / 4, e = b % 4, g = (b - (b + 8) / 25 + 1) / 3;
        const int h = (19 * a + b - d - g + 15) % 30, i = c / 4, k = c % 4, l = (32 + 2 * e + 2 * i - h - k) % 7;
        const int q = h + l - 7 * ((a + 11 * h + 22 * l) / 451) + 114;
        return make_day(y, q / 31, q % 31 + 1);
    }
    long check(long d) const {
        if (d < first_ || d > last_) throw std::invalid_argument("data " + iso(d) + " fora do calendario (2000 a 2099)");
        return d;
    }
    long rank(long d) const { return static_cast<long>(std::lower_bound(days_.begin(), days_.end(), check(d)) - days_.begin()); }
    long first_, last_;
    std::vector<long> days_;
};

}  // namespace qf::xa::book_io
