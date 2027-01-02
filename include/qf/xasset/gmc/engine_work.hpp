#pragma once
// MEMÓRIA DE TRABALHO: o caminho corrente de uma thread, os adjuntos dele e o acumulador de um lote.

#include <cstdint>
#include <memory>
#include <vector>

#include "qf/xasset/gmc/engine.hpp"

namespace qf::xa::gmc {

// ---- memória de trabalho de uma thread ---------------------------------------
template <class T>
struct GenericEngine::Work {
    explicit Work(const GenericEngine& e)
        : z(e.n_draw_ * (e.nodes_.size() - 1)), W(e.n_draw_), inc(e.Mact_), f(e.mkt_.curves.size()),
          spread(e.mkt_.curves.size()), cum(e.Mact_ + 1), lnS(e.mkt_.scalars.size()), lnB(e.nodes_.size()),
          S(e.mkt_.scalars.size() * e.nodes_.size()), df(e.slots_.size()), ring(e.ring_ * e.trades_.size()),
          held(e.groups_.size()), first(e.trades_.size()), lnBp(e.proj_.size() * e.nodes_.size()), lnR(e.floats_.size()),
          edge(e.edge_.begin(), e.edge_.end()), alive(e.barriers_.size() * e.nodes_.size(), T(1.0)), peak(e.lookbacks_.size() * e.nodes_.size()),
          peak_at(e.lookbacks_.size() * e.nodes_.size(), kNone), lnU(e.lookbacks_.empty() ? 0 : 2 * e.mkt_.scalars.size() * (e.nodes_.size() - 1)) {}
    std::vector<double> z, W, inc;        // z: [fator][passo]
    std::vector<std::vector<T>> f;        // só curvas-base ativas
    std::vector<std::vector<T>> spread;   // só curvas derivadas ativas
    std::vector<T> cum, lnS, lnB, S, df;  // S: [ativo][nó]
    std::vector<T> ring;                  // [nó % linhas][trade]
    std::vector<T> held;
    // Só em MtaMethod::Boundary: o que é preciso para refazer o saldo do caminho em double
    struct Margin {
        T v{};                                // MtM defasado
        double after = 0.0;                   // saldo depois da chamada
        bool call_date = false, dead = false; // há chamada; todos os trades venceram
    };
    std::vector<T> init;                  // saldo inicial de cada grupo
    std::vector<Margin> margin;           // [exposição][grupo]
    std::vector<T> weight;                // [netting set]: World::Path na data corrente
    std::vector<double> path;             // [exposição][netting set]: o mesmo, guardado para refazer o saldo
    std::vector<double> net, fnet, disc;  // E [exposição][netting set], F [exposição][funding], D [exposição]
    std::vector<std::uint32_t> first;     // primeiro fluxo ainda por pagar de cada trade
    std::vector<T> lnBp;                  // [proj_][nó]: conta que capitaliza a curva de projeção
    std::vector<T> avg;                   // termos da média que ainda não fixaram (peso x forward)
    std::vector<T> lnR;                   // por FloatFlow Term: ln R, gravado no nó do fixing
    std::vector<T> edge;                  // [barreira][nó]: ln da fronteira de exercício das americanas
    std::vector<T> alive;                 // [barreira][nó]: probabilidade de não ter tocado até o nó, dado o caminho nos nós
    std::vector<T> peak;                  // [lookback][nó]: ln do máximo (ou mínimo) até o nó
    std::vector<std::uint32_t> peak_at;   // idem: nó em que termina o passo do extremo. 0: o câmbio de hoje; kNone: o já observado
    std::vector<double> lnU;              // [ativo, mínimo ou máximo][passo]: ln do uniforme que sorteia o extremo dentro do passo
    std::vector<Vec> here;                // [conta de derivadas]: valor da data corrente em cada medida
    std::vector<Vec> by_set;              // só com path_values_by_set: as medidas do cenário em cada netting set
    std::vector<double> dvar;             // scatter_asian: derivadas da variância na vol de cada faixa
    const TapeVol* tv = nullptr;
};

// Adjuntos do caminho na passada de trás para a frente (vega)
struct GenericEngine::VegaPath {
    explicit VegaPath(const GenericEngine& e)
        : lnP(e.slots_.size()), lnB(e.nodes_.size()), lnS(e.mkt_.scalars.size() * e.nodes_.size()),
          f(e.mkt_.curves.size() * e.Mact_), sumS(e.mkt_.scalars.size()), lnBp(e.proj_.size() * e.nodes_.size()),
          sumBp(e.proj_.size()), lnR(e.floats_.size()), hot(e.mkt_.curves.size()), bonds(e.mkt_.curves.size()) {}
    std::vector<Vec> lnP;  // por título, só da data corrente
    std::vector<Vec> lnB;  // por nó
    std::vector<Vec> lnS;  // [ativo][nó]
    std::vector<Vec> f;    // [curva-base][balde]: adjunto de f_c[j] logo depois do passo corrente
    std::vector<Vec> sumS;
    std::vector<Vec> lnBp, sumBp;  // contas de projeção
    std::vector<Vec> lnR;          // taxas Term: esperam aqui até a passada voltar ao nó do fixing
    std::vector<char> hot;         // [curva-base]: f tem algo. Os zeros não precisam ser levados para trás
    std::vector<char> bonds;       // [curva]: lnP tem algo na data corrente
    Vec sumB{};
};

// Pesos do caminho, por medida, para a passada 2
struct GenericEngine::PathAdjoint {
    explicit PathAdjoint(const GenericEngine& e)
        : wV(e.expo_.size() * e.sets_.size()), wF(e.expo_.size() * e.n_fund_),
          wC(e.expo_.size() * e.groups_.size()), slope(wC.size()), carry(wC.size()), wLag(wC.size()),
          slope0(e.groups_.size()), wInit(e.groups_.size()), jump(wC.size()), jump0(e.groups_.size()) {
        for (std::size_t s = 0; e.cfg_.vega && s < e.n_grads(); ++s) vega.emplace_back(e);
    }
    std::vector<VegaPath> vega;       // por conta de derivadas (grad_of). Vazio sem vega
    std::vector<Vec> wV;              // [exposição][netting set]: peso de V via E (CVA e DVA)
    std::vector<double> wF;           // [exposição][funding]: d FVA / d F
    std::vector<Vec> wC;              // [exposição][grupo]: peso DIRETO do saldo C_g em cada medida
    std::vector<double> slope;        // d saldo / d V_lag
    std::vector<double> carry;        // d saldo / d saldo anterior
    std::vector<Vec> wLag;            // peso de V_g(t - MPOR) usado na data de exposição
    std::vector<double> slope0;
    std::vector<Vec> wInit;
    std::vector<Vec> jump, jump0;     // termo de fronteira do MTA: peso de V_lag e do saldo inicial

    // Reverso da recursão  saldo_e = carry * saldo_{e-1} + slope * V_lag,e.  A recursão é
    // uma só; os adjuntos são um por medida, porque E, F e C pesam o saldo de formas diferentes
    // (sem reuso, por exemplo, o colateral recebido entra no CVA e não no FVA).
    void sweep_collateral(const GenericEngine& en) {
        const std::size_t E = en.expo_.size(), G = en.groups_.size();
        for (std::size_t g = 0; g < G; ++g) {
            Vec adj{};
            for (std::size_t e = E; e-- > 0;) {
                const std::size_t i = e * G + g;
                for (std::size_t m = 0; m < kMeasures; ++m) {
                    adj[m] += wC[i][m];
                    wLag[i][m] = adj[m] * slope[i] + jump[i][m];
                    adj[m] *= carry[i];
                }
            }
            for (std::size_t m = 0; m < kMeasures; ++m) wInit[g][m] = (adj[m] + jump0[g][m]) * slope0[g];
        }
    }
};

// Híbrido: adjuntos que esperam o fim da rodada para virar derivada do mercado
struct GenericEngine::Grad {
    Grad() = default;
    explicit Grad(const GenericEngine& e)
        : G(e.mkt_.curves.size() * e.nodes_.size()), X(e.mkt_.scalars.size()), edge(e.edge_.size()) {
        if (!e.cfg_.vega) return;
        vol.resize(e.n_vol_), mu.resize(e.n_mu_), sig.resize(e.sg_.size()), conv.resize(e.n_conv_);
    }
    std::vector<Vec> G, X;   // de G_c(nó) e de ln S0
    std::vector<Vec> edge;   // da fronteira de exercício
    std::vector<Vec> vol, mu, sig, conv;  // vega: s[c][k][d], mu[c][faixa][d], vol do ativo por faixa, K por fluxo e nó
    static void sum(std::vector<Vec>& a, const std::vector<Vec>& b) {
        if (a.size() < b.size()) a.resize(b.size(), Vec{});
        for (std::size_t i = 0; i < b.size(); ++i)
            for (std::size_t m = 0; m < kMeasures; ++m) a[i][m] += b[i][m];
    }
    void add(const Grad& o) {
        sum(G, o.G), sum(X, o.X), sum(edge, o.edge), sum(vol, o.vol), sum(mu, o.mu), sum(sig, o.sig), sum(conv, o.conv);
    }
};

struct GenericEngine::Acc {
    Acc(const GenericEngine& e, SensMode m)
        : epe(e.expo_.size() * e.sets_.size()), ene(epe.size()), rec(epe.size()), post(epe.size()),
          epeF(e.expo_.size() * e.n_fund_), eneF(epeF.size()) {
        for (std::size_t k = 0; m == SensMode::Hybrid && k < e.n_grads(); ++k) grad.emplace_back(e);
    }
    std::vector<double> epe, ene, rec, post, epeF, eneF;
    std::vector<Grad> grad;  // por conta de derivadas (grad_of)
    std::vector<Vec> tape;   // fita: adjuntos dos nós antes da marca
    Vec m1{}, m2{};
    void add(const Acc& o) {
        auto sum = [](std::vector<double>& a, const std::vector<double>& b) {
            for (std::size_t i = 0; i < a.size(); ++i) a[i] += b[i];
        };
        sum(epe, o.epe), sum(ene, o.ene), sum(rec, o.rec), sum(post, o.post);
        sum(epeF, o.epeF), sum(eneF, o.eneF);
        Grad::sum(tape, o.tape);
        for (std::size_t k = 0; k < grad.size(); ++k) grad[k].add(o.grad[k]);
        for (std::size_t m = 0; m < kMeasures; ++m) m1[m] += o.m1[m], m2[m] += o.m2[m];
    }
};

}  // namespace qf::xa::gmc
