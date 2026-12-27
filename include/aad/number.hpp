#pragma once
// =============================================================================
//  aad::Number: um double que se grava na fita
// =============================================================================
//
// Por sobrecarga de operadores, uma expressão como
//
//      Number y = x * exp(-r * t);
//
// calcula o valor normalmente e grava dois nós na fita: um para exp e um para
// a multiplicação. (r * t com t double vira um nó unário.)
//
// Todo o código financeiro (modelos, produtos, fórmulas) é escrito como
// template <class T>. Com T = double ele roda na velocidade máxima, sem
// derivadas. Com T = aad::Number ele grava a fita e entrega as sensibilidades.
// É o mesmo código-fonte nos dois casos.
//
// Otimização importante: um Number criado a partir de um double (uma
// constante) é INATIVO, ou seja, não ocupa nó na fita. Uma operação só grava
// nó se pelo menos um argumento for ativo. Por isso "2.0 * x" grava 1 nó
// unário, e "2.0 * 3.0" não grava nada.

#include <cmath>
#include <stdexcept>

#include "aad/tape.hpp"

namespace aad {

class Number {
public:
    // Fita ativa DESTA thread. Cada thread grava na sua própria fita, o que
    // permite paralelizar o Monte Carlo sem lock (veja qf/engine.hpp).
    inline static thread_local Tape* tape = nullptr;

    Number() = default;
    Number(double v) : value_(v) {}  // implícito de propósito: constante inativa

    double value() const { return value_; }
    Index node() const { return node_; }
    bool active() const { return node_ != kInactive; }

    // Declara esta variável como ENTRADA: cria uma folha na fita. Depois da
    // propagação, adjoint() desta folha é d(saída)/d(esta entrada).
    void put_on_tape() {
        if (!tape) throw std::logic_error("Number::put_on_tape sem fita ativa nesta thread");
        node_ = tape->record_leaf();
    }
    double& adjoint() { return tape->adjoint(node_); }
    double adjoint_or_zero() const { return active() ? tape->adjoint(node_) : 0.0; }

    static Number from_node(double v, Index n) {
        Number x(v);
        x.node_ = n;
        return x;
    }

    Number& operator+=(const Number& o);
    Number& operator-=(const Number& o);
    Number& operator*=(const Number& o);
    Number& operator/=(const Number& o);

private:
    double value_ = 0.0;
    Index node_ = kInactive;
};

// ---- fábrica de nós (pulando argumentos inativos) ---------------------------
inline Number unary_op(double v, const Number& a, double da) {
    if (!a.active()) return Number(v);
    return Number::from_node(v, Number::tape->record_unary(a.node(), da));
}

inline Number binary_op(double v, const Number& a, double da, const Number& b, double db) {
    if (a.active() && b.active())
        return Number::from_node(v, Number::tape->record_binary(a.node(), da, b.node(), db));
    if (a.active()) return Number::from_node(v, Number::tape->record_unary(a.node(), da));
    if (b.active()) return Number::from_node(v, Number::tape->record_unary(b.node(), db));
    return Number(v);
}

// ---- aritmética: valor + derivadas locais -----------------------------------
// Como o construtor a partir de double é implícito, estas versões também
// cobrem Number op double e double op Number.
inline Number operator+(const Number& a, const Number& b) {
    return binary_op(a.value() + b.value(), a, 1.0, b, 1.0);
}
inline Number operator-(const Number& a, const Number& b) {
    return binary_op(a.value() - b.value(), a, 1.0, b, -1.0);
}
inline Number operator*(const Number& a, const Number& b) {
    return binary_op(a.value() * b.value(), a, b.value(), b, a.value());
}
inline Number operator/(const Number& a, const Number& b) {
    const double inv = 1.0 / b.value();
    const double v = a.value() * inv;
    return binary_op(v, a, inv, b, -v * inv);  // d(a/b)/db = -a/b^2
}
inline Number operator-(const Number& a) { return unary_op(-a.value(), a, -1.0); }
inline Number operator+(const Number& a) { return a; }

inline Number& Number::operator+=(const Number& o) { return *this = *this + o; }
inline Number& Number::operator-=(const Number& o) { return *this = *this - o; }
inline Number& Number::operator*=(const Number& o) { return *this = *this * o; }
inline Number& Number::operator/=(const Number& o) { return *this = *this / o; }

// Comparações usam só o valor. Um "if" em cima de um Number escolhe um ramo,
// e a derivada é a do ramo escolhido (derivada "por partes").
inline bool operator<(const Number& a, const Number& b) { return a.value() < b.value(); }
inline bool operator>(const Number& a, const Number& b) { return a.value() > b.value(); }
inline bool operator<=(const Number& a, const Number& b) { return a.value() <= b.value(); }
inline bool operator>=(const Number& a, const Number& b) { return a.value() >= b.value(); }

// ---- funções matemáticas ----------------------------------------------------
// Há versões double e Number com o mesmo nome. O código template chama
// aad::exp(x) e o compilador escolhe a versão certa conforme T.
inline double exp(double x) { return std::exp(x); }
inline double log(double x) { return std::log(x); }
inline double sqrt(double x) { return std::sqrt(x); }
inline double pow(double x, double p) { return std::pow(x, p); }
inline double abs(double x) { return std::fabs(x); }

inline Number exp(const Number& x) {
    const double e = std::exp(x.value());
    return unary_op(e, x, e);
}
inline Number log(const Number& x) { return unary_op(std::log(x.value()), x, 1.0 / x.value()); }
inline Number sqrt(const Number& x) {
    const double s = std::sqrt(x.value());
    return unary_op(s, x, 0.5 / s);
}
inline Number pow(const Number& x, double p) {
    const double v = std::pow(x.value(), p);
    return unary_op(v, x, p * std::pow(x.value(), p - 1.0));
}
inline Number abs(const Number& x) { return x.value() >= 0.0 ? x : -x; }

inline double normal_pdf(double x) { return 0.39894228040143267794 * std::exp(-0.5 * x * x); }
inline double normal_cdf(double x) { return 0.5 * std::erfc(-x * 0.70710678118654752440); }
// N(x) gravado como UM nó só, com derivada analítica phi(x). Escrever erfc com
// operações elementares também funcionaria, mas geraria dezenas de nós.
inline Number normal_cdf(const Number& x) {
    return unary_op(normal_cdf(x.value()), x, normal_pdf(x.value()));
}

// max(x, 0). Derivada = 1 se x > 0, senão 0. Serve para calls/puts/caplets.
// Para payoffs DESCONTÍNUOS (digitais, barreiras) a derivada pathwise sai
// errada (é zero quase sempre). Nesses casos é preciso suavizar o payoff
// (veja docs/conceitos/memoria_aad_mc.md).
template <class T>
T positive_part(const T& x) {
    return x > 0.0 ? x : T(0.0);
}

}  // namespace aad
