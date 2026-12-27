#pragma once
// Utilitários para diferenciar uma função qualquer f(x) -> escalar.
//
//   auto f = [](const auto& x) { return x[0] * aad::exp(x[1]); };
//   std::vector<double> g;
//   double y = aad::gradient(f, {2.0, 0.5}, g);   // g = {e^0.5, 2 e^0.5}
//
// f precisa ser um lambda GENÉRICO (parâmetro "auto"), para poder ser
// chamado com std::vector<double> (diferenças finitas) e com
// std::vector<aad::Number> (AAD).

#include <cmath>
#include <vector>

#include "aad/number.hpp"

namespace aad {

// RAII: ativa uma fita nesta thread e restaura a anterior ao sair do escopo.
class TapeScope {
public:
    explicit TapeScope(Tape& t) : prev_(Number::tape) { Number::tape = &t; }
    ~TapeScope() { Number::tape = prev_; }
    TapeScope(const TapeScope&) = delete;
    TapeScope& operator=(const TapeScope&) = delete;

private:
    Tape* prev_;
};

template <class F>
double gradient(F&& f, const std::vector<double>& x, std::vector<double>& grad) {
    Tape tape;
    TapeScope scope(tape);

    std::vector<Number> xs(x.begin(), x.end());
    for (auto& v : xs) v.put_on_tape();  // 1) entradas viram folhas

    Number y = f(xs);  // 2) gravação

    grad.assign(x.size(), 0.0);
    if (y.active()) {
        y.adjoint() = 1.0;     // 3) semente: dy/dy = 1
        tape.propagate_all();  // 4) volta
        for (std::size_t i = 0; i < xs.size(); ++i) grad[i] = xs[i].adjoint();
    }
    return y.value();
}

// Diferença central, para conferência: 2 avaliações por entrada.
template <class F>
std::vector<double> fd_gradient(F&& f, const std::vector<double>& x, double rel_h = 1e-6) {
    std::vector<double> g(x.size());
    std::vector<double> xb = x;
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double h = rel_h * (std::fabs(x[i]) > 1.0 ? std::fabs(x[i]) : 1.0);
        xb[i] = x[i] + h;
        const double up = f(xb);
        xb[i] = x[i] - h;
        const double dn = f(xb);
        xb[i] = x[i];
        g[i] = (up - dn) / (2.0 * h);
    }
    return g;
}

}  // namespace aad
