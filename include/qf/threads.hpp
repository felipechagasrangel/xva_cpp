#pragma once
// Quantas threads um cálculo usa quando ninguém diz o número: os processadores lógicos da máquina, menos os que a variável de
// ambiente XVA_NUCLEOS_LIVRES manda deixar para o resto do PC. O resultado não depende do número de threads.

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>

namespace qf {

inline unsigned default_threads() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)  // getenv: ninguém muda o ambiente durante o cálculo
#endif
    const char* v = std::getenv("XVA_NUCLEOS_LIVRES");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    unsigned spare = 0;
    if (const std::string s = v ? v : ""; !s.empty()) {
        const auto [end, bad] = std::from_chars(s.data(), s.data() + s.size(), spare);
        if (bad != std::errc{} || end != s.data() + s.size()) throw std::invalid_argument("XVA_NUCLEOS_LIVRES: numero inteiro >= 0, e veio '" + s + "'");
    }
    const unsigned all = std::max(1u, std::thread::hardware_concurrency());
    return spare < all ? all - spare : 1u;
}

}  // namespace qf
