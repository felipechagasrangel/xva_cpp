#pragma once
// RESULTADOS: perfis, medidas, dump de caminho, e a integral que leva dos perfis ao XVA.

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

#include "qf/xasset/gmc/config.hpp"

namespace qf::xa::gmc {

// Posição do quantil numa amostra de n: a mesma para um netting set e para a soma de vários
inline std::size_t quantile_index(std::size_t n, double q) { return std::min(n - 1, static_cast<std::size_t>(q * static_cast<double>(n))); }

struct NettingSetResult {
    std::string id;
    std::vector<double> epe, ene;            // E[D max(E,0)], E[D max(-E,0)] por data (com CSA)
    std::vector<double> col_rec, col_post;   // sum_g E[D max(C_g,0)], sum_g E[D max(-C_g,0)]
    std::vector<double> pfe;           // quantil de max(V - C, 0), nas datas de t_pfe: mensais, ou as da grade com pfe_grid
    std::vector<float> exposure;       // [mês * cenários + cenário] max(V - C, 0), sem desconto. Só com path_exposures
    std::vector<std::array<double, 4>> paths;  // [cenário]{CVA, DVA, FVA, ColVA}, só com path_values_by_set
    std::vector<double> im, im_paid;   // margem inicial: média de E[D IM] e de E[D IM x remuneração] em cada período. Vazios: sem IM
    double cva = 0.0, dva = 0.0, colva = 0.0, mva = 0.0;
    double bcva() const { return cva - dva; }
};
struct FundingResult {
    std::string id;
    std::vector<double> epe, ene;      // E[D max(F,0)], E[D max(-F,0)] (ver FundingCollateral)
    double fca = 0.0, fba = 0.0, fva = 0.0;
};

// O que aconteceu com um grupo de colateral numa data de exposição
enum class MarginStatus : unsigned char {
    Settled,    // todos os trades venceram: o colateral volta
    BeforeMpor, // t < MPOR: ainda não há chamada
    OffSchedule,// fora do calendário de margem
    Unchanged,  // o exigido já era o saldo
    BlockedByMta,
    Called,
    Released    // fora do calendário, mas um trade venceu: volta o colateral dele
};
struct MarginCall {
    MarginStatus status = MarginStatus::BeforeMpor;
    double v_lag = 0.0, required = 0.0, before = 0.0, after = 0.0;  // v_lag: MtM em t - MPOR
    bool operator==(const MarginCall&) const = default;
};

struct PathDump {
    std::size_t scenario = 0;
    std::vector<double> z;        // normais independentes (já com o sinal do par)
    std::vector<double> log_b;    // por data da grade
    std::vector<double> spots;    // [ativo ativo][data]
    std::vector<double> mtm;      // [data de exposição][netting set], sem colateral
    std::vector<double> exposure; // [data de exposição][netting set], V - C
    std::vector<double> t, t_node;     // datas de exposição; datas da grade (log_b e spots)
    std::vector<MarginCall> margin;    // [data de exposição][grupo de colateral]
    double cva = 0.0, dva = 0.0, fva = 0.0, colva = 0.0;  // contribuição do cenário
    bool operator==(const PathDump&) const = default;
};

struct KvaSet {
    std::string id;
    std::vector<double> ead, k_ccr, k_cva;  // E[D EAD] e E[D K] por data. k_cva: a parte de Euler, já com a sobrevivência do cliente
    double ccr = 0.0, cva = 0.0;            // o KVA deste netting set
    double cva_alone = 0.0;                 // o que o capital de CVA custaria se ele fosse a única contraparte
    double total() const { return ccr + cva; }
};
struct KvaResult {
    double ccr = 0.0, cva = 0.0;
    std::vector<KvaSet> sets;  // vazio: desligado
    double total() const { return ccr + cva; }
};

// As derivadas de um netting set, quando vários dividem a rodada
struct SetGradients {
    VolState vcva, vdva, vfva, vcolva;
    State dcva, ddva, dfva, dcolva, dmva;
};
struct GenericResult {
    double cva = 0.0, dva = 0.0, fca = 0.0, fba = 0.0, fva = 0.0, colva = 0.0;
    double mva = 0.0;  // custo de financiar a margem inicial. Sem erro padrão: não é simulado
    double cva_se = 0.0, dva_se = 0.0, fva_se = 0.0, colva_se = 0.0;
    double bcva() const { return cva - dva; }
    double total() const { return cva - dva + fca - fba + colva + mva; }  // a deduzir de V(0)
    KvaResult kva;  // fora de total(): é custo econômico, e não ajuste contábil do preço
    double total_with_kva() const { return total() + kva.total(); }
    std::vector<double> t;       // datas de exposição (a última posição é o fim do último intervalo)
    std::vector<double> t_pfe;
    std::vector<NettingSetResult> sets;
    std::vector<FundingResult> funding;
    VolState vcva, vdva, vfva, vcolva;  // d/d vol absoluta (só com GenericConfig::vega e sensibilidades)
    State dcva, ddva, dfva, dcolva;  // gradientes (vazios em SensMode::None)
    State dmva;                      // só desconto e câmbio, com o perfil de margem parado. A vega é zero
    std::vector<SetGradients> by_set;  // por netting set, só com gradients_by_set. Os de cima são a soma
    double seconds = 0.0;
    unsigned threads = 1;
    std::size_t tape_peak_nodes = 0, tape_bytes = 0;  // maior fita de uma thread; soma das fitas
    std::vector<PathDump> traces;                     // na ordem de config.trace
    std::vector<std::array<double, 4>> paths;         // [cenário]{CVA, DVA, FVA, ColVA}, só com path_values
};

// ---- do perfil ao XVA: tudo o que depende de spread entra aqui, linear nos perfis --------
struct XvaCurves {
    std::vector<StepCurve> hazard;  // por netting set
    std::vector<double> lgd;
    OwnCredit own;
    FundingCurves fund;
    StepCurve col_rec = flat_curve(0.0), col_post = flat_curve(0.0);
    bool survival_weighting = true;
    FundingScope scope = FundingScope::NettingSet;
    XvaCurves only(std::size_t n) const {  // as do netting set n
        XvaCurves c = *this;
        c.hazard = {hazard[n]}, c.lgd = {lgd[n]};
        return c;
    }
};

// Peso de cada data em cada medida. O MESMO vetor pondera os caminhos (adjoint) e os perfis.
struct XvaWeights {
    std::vector<double> cva, dva, rec, post;  // [data][netting set]
    std::vector<double> im_borrow, im_paid;   // idem, sempre com Q_C Q_B: a margem volta quando um dos dois quebra
    std::vector<double> borrow, lend;         // [data][conjunto de funding]
};
inline XvaWeights xva_weights(const std::vector<double>& t, const XvaCurves& c) {
    const std::size_t E = t.size() - 1, N = c.hazard.size();
    XvaWeights w;
    for (std::size_t e = 0; e < E; ++e) {
        const double dt = t[e + 1] - t[e];
        const double qb = std::exp(-c.own.hazard.integral(t[e])), qb1 = std::exp(-c.own.hazard.integral(t[e + 1]));
        const double sb = c.fund.borrow.at(t[e]) * dt, sl = c.fund.lend.at(t[e]) * dt;
        const double wb = c.survival_weighting ? qb : 1.0;
        for (std::size_t n = 0; n < N; ++n) {
            const double qc = std::exp(-c.hazard[n].integral(t[e])), qc1 = std::exp(-c.hazard[n].integral(t[e + 1]));
            const double wc = c.survival_weighting ? qc : 1.0;
            w.cva.push_back(c.lgd[n] * (qc - qc1) * wb);
            w.dva.push_back(c.own.lgd * (qb - qb1) * wc);
            w.rec.push_back(c.col_rec.at(t[e]) * dt * wc * wb);
            w.post.push_back(c.col_post.at(t[e]) * dt * wc * wb);
            w.im_borrow.push_back(sb * wc * wb);
            w.im_paid.push_back(dt * wc * wb);
            if (c.scope == FundingScope::NettingSet) {
                w.borrow.push_back(sb * wc * wb);
                w.lend.push_back(sl * wc * wb);
            }
        }
        if (c.scope == FundingScope::Portfolio) {
            w.borrow.push_back(sb * wb);
            w.lend.push_back(sl * wb);
        }
    }
    return w;
}

struct XvaMeasures {
    double cva = 0.0, dva = 0.0, fca = 0.0, fba = 0.0, colva = 0.0, mva = 0.0;
    double fva() const { return fca - fba; }
    double bcva() const { return cva - dva; }
    double total() const { return cva - dva + fca - fba + colva + mva; }
    XvaMeasures& operator+=(const XvaMeasures& o) {
        cva += o.cva, dva += o.dva, fca += o.fca, fba += o.fba, colva += o.colva, mva += o.mva;
        return *this;
    }
};
inline XvaMeasures operator-(const XvaMeasures& a, const XvaMeasures& b) {
    return {a.cva - b.cva, a.dva - b.dva, a.fca - b.fca, a.fba - b.fba, a.colva - b.colva, a.mva - b.mva};
}
struct XvaIntegral {
    XvaMeasures total;
    std::vector<XvaMeasures> sets;     // sem fca/fba
    std::vector<XvaMeasures> funding;  // só fca/fba, por conjunto de funding
};
// XVA dos perfis de `r` (r.t, r.sets, r.funding) com as curvas dadas, sem simular
inline XvaIntegral integrate(const GenericResult& r, const XvaCurves& c) {
    const std::size_t N = r.sets.size(), U = r.funding.size(), E = r.t.size() - 1;
    if (c.hazard.size() != N || c.lgd.size() != N || U != (c.scope == FundingScope::Portfolio ? 1 : N))
        throw std::invalid_argument("integrate: curvas de outro portfolio ou de outro FundingScope");
    const XvaWeights w = xva_weights(r.t, c);
    XvaIntegral o;
    o.sets.resize(N);
    o.funding.resize(U);
    for (std::size_t e = 0; e < E; ++e) {
        for (std::size_t n = 0; n < N; ++n) {
            const auto& p = r.sets[n];
            o.sets[n].cva += w.cva[e * N + n] * p.epe[e];
            o.sets[n].dva += w.dva[e * N + n] * p.ene[e];
            o.sets[n].colva += w.rec[e * N + n] * p.col_rec[e] - w.post[e * N + n] * p.col_post[e];
            if (!p.im.empty()) o.sets[n].mva += w.im_borrow[e * N + n] * p.im[e] - w.im_paid[e * N + n] * p.im_paid[e];
        }
        for (std::size_t u = 0; u < U; ++u) {
            o.funding[u].fca += w.borrow[e * U + u] * r.funding[u].epe[e];
            o.funding[u].fba += w.lend[e * U + u] * r.funding[u].ene[e];
        }
    }
    for (const auto& s : o.sets) o.total += s;
    for (const auto& s : o.funding) o.total += s;
    return o;
}

}  // namespace qf::xa::gmc
