#pragma once
// =============================================================================
//  A FITA (tape) do AAD
// =============================================================================
//
// AAD = Adjoint Algorithmic Differentiation (modo reverso).
//
// Ideia em duas fases:
//
//  1) Gravação (forward): o código roda normalmente, mas cada operação
//     elementar (+, *, exp, ...) grava um NÓ na fita com:
//        - quem são os seus argumentos (índices de nós anteriores)
//        - as derivadas locais  d(resultado)/d(argumento)
//
//  2) Propagação (backward): começamos com  adj(saída) = 1  e percorremos a
//     fita de trás para frente aplicando a regra da cadeia:
//        adj(argumento) += derivada_local * adj(nó)
//     No fim, adj(entrada_i) = d(saída)/d(entrada_i) para TODAS as entradas,
//     a um custo de ~2 a 5 vezes o de uma avaliação, independentemente do
//     número de entradas. Bump & revalue custaria (n_entradas + 1) avaliações.
//
// Memória: cada nó custa sizeof(Node) = 40 bytes. Um Monte Carlo gravado
// inteiro (todos os caminhos) ocupa  n_caminhos * nós_por_caminho * 40  bytes,
// o que estoura a RAM rapidamente. A solução é a MARCA (veja set_mark e
// docs/conceitos/memoria_aad_mc.md): a fita guarda só a inicialização do
// modelo mais UM caminho de cada vez.
//
// Todos os nós têm no máximo 2 argumentos, porque é isso que operações
// elementares precisam. Com isso o nó tem tamanho fixo, e a fita é um
// array contíguo sem nenhuma alocação por nó.

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace aad {

using Index = std::uint32_t;
inline constexpr Index kInactive = 0xFFFFFFFFu;  // "não está na fita" (constante)

struct Node {
    double der[2];          // derivadas locais d(nó)/d(arg[j])
    double adj;             // adjunto: d(saída)/d(nó), preenchido na volta
    Index arg[2];           // índices dos argumentos na fita
    std::uint32_t n_args;   // 0 (folha/entrada), 1 (unário) ou 2 (binário)
};
static_assert(sizeof(Node) == 40, "layout inesperado do Node");

struct TapeStats {
    std::size_t peak_nodes = 0;     // maior número de nós vivos ao mesmo tempo
    std::size_t capacity_bytes = 0; // memória realmente reservada (capacity)
    std::size_t mark_nodes = 0;     // nós antes da marca (init do modelo)
};

class Tape {
public:
    explicit Tape(std::size_t reserve_nodes = std::size_t{1} << 16) {
        nodes_.reserve(reserve_nodes);
    }

    // ---- gravação -----------------------------------------------------------
    Index record_leaf() { return record(0, kInactive, 0.0, kInactive, 0.0); }
    Index record_unary(Index a, double da) { return record(1, a, da, kInactive, 0.0); }
    Index record_binary(Index a, double da, Index b, double db) {
        return record(2, a, da, b, db);
    }

    double& adjoint(Index i) { return nodes_[i].adj; }
    double adjoint(Index i) const { return nodes_[i].adj; }

    // ---- marca: o truque central para Monte Carlo ---------------------------
    //
    //   [ entradas | init do modelo ] MARCA [ caminho atual ]
    //   \______ fica para sempre ____/      \_ apagado a cada caminho _/
    //
    // Para cada caminho: rewind_to_mark() -> grava o caminho ->
    // propagate_to_mark(). Os adjuntos dos nós ANTES da marca vão ACUMULANDO a
    // contribuição de todos os caminhos. No final, uma única
    // propagate_mark_to_start() leva esse acumulado até as entradas.
    void set_mark() { mark_ = nodes_.size(); }
    void rewind_to_mark() { nodes_.resize(mark_); }  // mantém a capacity: sem realocar
    void clear() {
        nodes_.clear();
        mark_ = 0;
    }
    void reset_adjoints() {
        for (auto& n : nodes_) n.adj = 0.0;
    }

    // ---- propagação reversa -------------------------------------------------
    void propagate_all() { propagate(nodes_.size(), 0); }
    void propagate_to_mark() { propagate(nodes_.size(), mark_); }
    void propagate_mark_to_start() { propagate(mark_, 0); }

    // ---- diagnóstico --------------------------------------------------------
    std::size_t size() const { return nodes_.size(); }
    std::size_t mark() const { return mark_; }
    TapeStats stats() const {
        return {peak_nodes_, nodes_.capacity() * sizeof(Node), mark_};
    }

private:
    Index record(std::uint32_t n, Index a, double da, Index b, double db) {
        if (nodes_.size() >= kInactive) throw std::length_error("fita AAD cheia");
        nodes_.push_back(Node{{da, db}, 0.0, {a, b}, n});  // adjunto nasce zerado
        if (nodes_.size() > peak_nodes_) peak_nodes_ = nodes_.size();
        return static_cast<Index>(nodes_.size() - 1);
    }

    // Percorre os nós [begin, end) de trás para frente.
    void propagate(std::size_t end, std::size_t begin) {
        Node* nodes = nodes_.data();
        for (std::size_t i = end; i-- > begin;) {
            const Node& nd = nodes[i];
            const double a = nd.adj;
            if (a == 0.0) continue;  // nó que não influencia a saída
            for (std::uint32_t j = 0; j < nd.n_args; ++j)
                nodes[nd.arg[j]].adj += nd.der[j] * a;
        }
    }

    // std::vector simples para fins didáticos. Em produção (Savine, XAD...)
    // usa-se uma lista de blocos fixos: crescer não copia a fita inteira e não
    // causa o pico de memória de 1.5x a 2x de uma realocação do vector.
    std::vector<Node> nodes_;
    std::size_t mark_ = 0;
    std::size_t peak_nodes_ = 0;
};

}  // namespace aad
