#pragma once
// Cholesky templated: funciona com double e com aad::Number.
//
// Com Number, a decomposição inteira entra na fita. Como ela só depende dos
// parâmetros (correlações, vols, a), o gerador a faz em init(), ANTES da
// marca: é gravada uma vez e propagada uma vez, não uma vez por caminho.

#include <stdexcept>
#include <vector>

#include "aad/number.hpp"

namespace qf::xa {

inline double value_of(double x) { return x; }
inline double value_of(const aad::Number& x) { return x.value(); }

// A: n x n simétrica positiva definida, row-major. Devolve L (row-major,
// triangular inferior, zeros acima da diagonal) com A = L L^T.
template <class T>
std::vector<T> cholesky(const std::vector<T>& A, std::size_t n) {
    if (A.size() != n * n) throw std::invalid_argument("cholesky: tamanho errado");
    std::vector<T> L(n * n, T(0.0));
    for (std::size_t j = 0; j < n; ++j) {
        T d = A[j * n + j];
        for (std::size_t k = 0; k < j; ++k) d -= L[j * n + k] * L[j * n + k];
        if (!(value_of(d) > 0.0))
            throw std::domain_error("cholesky: matriz nao e positiva definida (correlacoes inconsistentes?)");
        const T ljj = aad::sqrt(d);
        L[j * n + j] = ljj;
        for (std::size_t i = j + 1; i < n; ++i) {
            T s = A[i * n + j];
            for (std::size_t k = 0; k < j; ++k) s -= L[i * n + k] * L[j * n + k];
            L[i * n + j] = s / ljj;
        }
    }
    return L;
}

}  // namespace qf::xa
