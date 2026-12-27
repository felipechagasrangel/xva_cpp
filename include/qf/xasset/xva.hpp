#pragma once
// =============================================================================
//  Exposição do netting set e do portfólio; XVA: CVA, DVA, FCA, FBA
// =============================================================================
//
// Passo 1  portfolio_profile(portfólio, simulação, apreçamento, cfg)
//          netting_set_profile(ns, ...)  = o mesmo, com um netting set só
//   Simula UM cubo para o portfólio inteiro (todos os trades de todos os
//   netting sets veem os mesmos cenários: é isso que faz o netting e a
//   compensação de funding funcionarem) e, em cada data t, para cada netting set:
//
//     V(t)   = sum_k V_k(t)                        MtM líquido (Pricer, neutro ao risco)
//     C_g(t) = colateral do grupo g (um por CSA), pela regra do CSA aplicada a
//              V_g(t - MPOR_g), só com os trades do grupo ainda vivos em t
//     E(t)   = V(t) - sum_g C_g(t)                 exposição colateralizada
//     F(t)   = V(t) - sum_g C_g(t)                 necessidade de funding, onde um grupo
//              sem reuso entra com min(C_g, 0) (colateral recebido não financia)
//
//   e guarda as médias descontadas E[D max(E,0)], E[D min(E,0)], E[D max(F,0)],
//   E[D min(F,0)] (D = 1/conta DI). No nível do portfólio guarda também
//
//     F_port(t) = sum_ns F_ns(t)   ->  E[D max(F_port,0)], E[D min(F_port,0)]
//
//   porque a tesouraria capta o LÍQUIDO do livro: um netting set que precisa de
//   caixa é financiado pelo caixa que outro libera.
//
// Passo 2  compute_xva(perfil, curvas)               (um netting set)
//          compute_portfolio_xva(perfil, curvas)     (portfólio)
//   Integra no tempo contra as curvas de crédito e funding. Com a grade
//   t_0 = 0 < t_1 < ... < t_n = vencimento e independência entre exposição e
//   default (sem wrong-way risk):
//
//     CVA = LGD_C sum_i EPE*(t_i) [Q_C(t_i) - Q_C(t_{i+1})] Q_B(t_i)
//     DVA = LGD_B sum_i ENE*(t_i) [Q_B(t_i) - Q_B(t_{i+1})] Q_C(t_i)      (ENE* = -E[D min(E,0)] >= 0)
//     FCA =       sum_i s_b(t_i) E[D max(F,0)](t_i) Q_C(t_i) Q_B(t_i) dt_i
//     FBA =       sum_i s_l(t_i) (-E[D min(F,0)])(t_i) Q_C(t_i) Q_B(t_i) dt_i
//
//   Q_C, Q_B: sobrevivência da contraparte e nossa. O fator Q_B no CVA
//   ("first to default") diz que só perdemos com o default da contraparte se
//   ainda estivermos vivos; desligue com survival_weighting = false para o
//   CVA unilateral clássico.
//
//   No portfólio: CVA e DVA são a soma dos netting sets (cada um com a sua
//   curva). O FVA pode ser calculado por netting set (soma) ou no líquido do
//   portfólio (padrão), com F_port e peso Q_B(t) só: o default de UMA
//   contraparte não encerra o funding do livro, e um Q_C por netting set não
//   cabe dentro do max() sem guardar cada caminho (ver docs/conceitos/credito_csa_xva.md, seção 9.5).
//
//   Valor ajustado = V(0) - CVA + DVA - FCA + FBA
//
// A soma usa o ponto da ESQUERDA de cada intervalo (EPE em t_i para o
// intervalo [t_i, t_{i+1})). O erro cai com max_dt; ver docs/conceitos/credito_csa_xva.md.

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "qf/xasset/credit.hpp"
#include "qf/xasset/engine.hpp"
#include "qf/xasset/exposure.hpp"
#include "qf/xasset/netting.hpp"

namespace qf::xa {

struct XvaConfig {
    std::size_t n_sims = 20000;
    std::uint64_t seed = 20261129;
    double max_dt = 0.25;       // passo máximo da grade de exposição (anos)
    double quantile = 0.975;    // PFE
};

struct NettingSetProfile {
    std::string id;
    double quantile = 0.975;
    double maturity = 0.0;
    double mpor = 0.0;  // maior MPOR entre os grupos de colateral (0 sem CSA)
    double v0 = 0.0;    // V(0) líquido (média; é determinístico)
    std::vector<double> t;
    // exposição colateralizada E = V - C
    std::vector<double> ee, ene, pfe;             // não descontadas
    std::vector<double> epe_disc, ene_disc;       // E[D max(E,0)], -E[D min(E,0)] (ambas >= 0)
    // comparação
    std::vector<double> pfe_uncollat;             // PFE de max(V,0), sem CSA
    std::vector<double> epe_disc_uncollat;        // E[D max(V,0)]
    std::vector<double> epe_disc_standalone;      // sum_k E[D max(V_k,0)], sem netting
    std::vector<double> collateral_mean;          // E[sum_g C_g]
    // funding
    std::vector<double> fund_pos_disc, fund_neg_disc;  // E[D max(F,0)], -E[D min(F,0)]
    // conferência: E[D(t) V(t)] = V(0) enquanto nenhum trade venceu (neutra ao risco)
    std::vector<double> mean_v_disc;
};

struct PortfolioProfile {
    std::string name;
    double maturity = 0.0;
    double v0 = 0.0;
    std::vector<NettingSetProfile> sets;   // na ordem do portfólio
    std::vector<double> t;                 // grade de exposição do portfólio (a de cada netting set é um prefixo)
    std::vector<double> fund_pos_disc, fund_neg_disc;  // do F_port = sum_ns F_ns
    std::vector<double> mean_v_disc;                   // E[D sum_ns V_ns]

    const NettingSetProfile& at(const std::string& id) const {
        for (const auto& p : sets)
            if (p.id == id) return p;
        throw std::out_of_range("PortfolioProfile: netting set inexistente " + id);
    }
};

namespace detail_xva {

inline double quantile_of(std::vector<double>& x, double q) {
    const std::size_t k = std::min(x.size() - 1, static_cast<std::size_t>(q * static_cast<double>(x.size())));
    std::nth_element(x.begin(), x.begin() + static_cast<std::ptrdiff_t>(k), x.end());
    return x[k];
}

// Estado de cada netting set durante a simulação.
struct NsWork {
    const NettingSet* ns = nullptr;
    std::size_t E = 0;                           // nº de datas de exposição (prefixo da grade do portfólio)
    std::vector<CollateralGroup> groups;
    std::vector<double> lag;                     // MPOR de cada grupo
    std::vector<std::vector<std::size_t>> sl;    // passo de t_i - MPOR_g, por grupo
    std::vector<std::vector<double>> pos, pos_u; // max(E,0) e max(V,0) por data e caminho (PFE)
    NettingSetProfile out;
};

inline PortfolioProfile profile_sets(const std::string& name, const std::vector<const NettingSet*>& sets,
                                     const Market& sim, const Market& pricing, const XvaConfig& cfg) {
    if (sets.empty()) throw std::invalid_argument("profile: sem netting sets");
    double T = 0.0;
    std::vector<double> dates;
    for (const NettingSet* ns : sets) {
        ns->validate();
        T = std::max(T, ns->maturity());
        for (double t : ns->dates()) dates.push_back(t);
    }

    // datas de exposição do portfólio: 0, datas dos trades, refinadas por max_dt
    std::vector<double> expo;
    for (double t : make_xgrid(dates, cfg.max_dt))
        if (t < T - 1e-12) expo.push_back(t);

    const std::size_t N = cfg.n_sims;
    std::vector<NsWork> w(sets.size());
    std::vector<double> all = expo;
    for (std::size_t j = 0; j < sets.size(); ++j) {
        NsWork& x = w[j];
        x.ns = sets[j];
        const double Tj = x.ns->maturity();
        while (x.E < expo.size() && expo[x.E] < Tj - 1e-12) ++x.E;
        x.groups = x.ns->collateral_groups();
        for (const auto& g : x.groups) {
            x.lag.push_back(g.csa.mpor());
            // datas de margem t - MPOR entram no cubo
            if (g.csa.mpor() > 0.0)
                for (std::size_t i = 0; i < x.E; ++i)
                    if (expo[i] - g.csa.mpor() > 1e-12) all.push_back(expo[i] - g.csa.mpor());
        }
    }
    for (double t : dates) all.push_back(t);
    const std::vector<double> grid = product_grid(all, sim, 0.0);

    const ScenarioCube<double> c = simulate(sim, grid, 0, N, cfg.seed);
    const Pricer p(pricing);

    std::vector<std::size_t> se(expo.size());
    for (std::size_t i = 0; i < expo.size(); ++i) se[i] = c.step_of(expo[i]);

    for (auto& x : w) {
        x.sl.assign(x.groups.size(), std::vector<std::size_t>(x.E, 0));
        for (std::size_t g = 0; g < x.groups.size(); ++g)
            for (std::size_t i = 0; i < x.E; ++i)
                x.sl[g][i] = expo[i] - x.lag[g] > 1e-12 ? c.step_of(expo[i] - x.lag[g]) : 0;
        NettingSetProfile& o = x.out;
        o.id = x.ns->id();
        o.quantile = cfg.quantile;
        o.maturity = x.ns->maturity();
        o.mpor = x.lag.empty() ? 0.0 : *std::max_element(x.lag.begin(), x.lag.end());
        o.t.assign(expo.begin(), expo.begin() + static_cast<std::ptrdiff_t>(x.E));
        for (auto* v : {&o.ee, &o.ene, &o.pfe, &o.epe_disc, &o.ene_disc, &o.pfe_uncollat, &o.epe_disc_uncollat,
                        &o.epe_disc_standalone, &o.collateral_mean, &o.fund_pos_disc, &o.fund_neg_disc,
                        &o.mean_v_disc})
            v->assign(x.E, 0.0);
        x.pos.assign(x.E, std::vector<double>(N));
        x.pos_u.assign(x.E, std::vector<double>(N));
    }

    PortfolioProfile out;
    out.name = name;
    out.maturity = T;
    out.t = expo;
    out.fund_pos_disc.assign(expo.size(), 0.0);
    out.fund_neg_disc.assign(expo.size(), 0.0);
    out.mean_v_disc.assign(expo.size(), 0.0);

    std::vector<double> f_port(expo.size()), vk, held;
    for (std::size_t s = 0; s < N; ++s) {
        std::fill(f_port.begin(), f_port.end(), 0.0);
        for (auto& x : w) {
            const auto& trades = x.ns->trades();
            const std::size_t K = trades.size();
            const bool netting = x.ns->netting_enforceable();
            NettingSetProfile& o = x.out;
            vk.assign(K, 0.0);
            held.assign(x.groups.size(), 0.0);
            for (std::size_t i = 0; i < x.E; ++i) {
                double v = 0.0, standalone = 0.0, neg_sa = 0.0;
                for (std::size_t k = 0; k < K; ++k) {
                    vk[k] = trades[k].mtm(c, s, se[i], p);
                    v += vk[k];
                    standalone += std::max(vk[k], 0.0);
                    neg_sa += std::min(vk[k], 0.0);
                }
                const double d = c.discount(s, se[i]);
                o.epe_disc_standalone[i] += d * standalone;
                o.mean_v_disc[i] += d * v;
                out.mean_v_disc[i] += d * v;
                if (!netting) {
                    // sem netting: cada trade é uma exposição separada (e o colateral não é reconhecido)
                    o.ee[i] += standalone;
                    o.ene[i] += neg_sa;
                    o.epe_disc[i] += d * standalone;
                    o.ene_disc[i] -= d * neg_sa;
                    o.epe_disc_uncollat[i] += d * standalone;
                    o.fund_pos_disc[i] += d * std::max(v, 0.0);
                    o.fund_neg_disc[i] -= d * std::min(v, 0.0);
                    f_port[i] += d * v;
                    x.pos[i][s] = standalone;
                    x.pos_u[i][s] = standalone;
                    continue;
                }

                // colateral de cada grupo ao longo do caminho (as chamadas são
                // sequenciais: o MTA depende do que já está em carteira)
                double C = 0.0, C_fund = 0.0;
                for (std::size_t g = 0; g < x.groups.size(); ++g) {
                    const CollateralGroup& gr = x.groups[g];
                    if (i == 0) {
                        double vg = 0.0;
                        for (std::size_t k : gr.trades) vg += vk[k];
                        held[g] = gr.balance ? *gr.balance : gr.csa.required(vg);
                    }
                    if (expo[i] - x.lag[g] > 1e-12) {
                        // Só os trades do grupo ainda vivos em t entram no colateral de t:
                        // um trade que liquidou dentro do MPOR leva o seu colateral junto
                        // (sem "picos" de fluxo de caixa; ver docs/conceitos/credito_csa_xva.md, seção do MPOR).
                        double vl = 0.0;
                        bool alive = false;
                        for (std::size_t k : gr.trades)
                            if (trades[k].maturity() > expo[i] + 1e-12) {
                                vl += trades[k].mtm(c, s, x.sl[g][i], p);
                                alive = true;
                            }
                        held[g] = alive ? gr.csa.call(held[g], vl) : 0.0;  // grupo encerrado: colateral devolvido
                    }
                    C += held[g];
                    C_fund += gr.csa.rehypothecation ? held[g] : std::min(held[g], 0.0);
                }
                const double e = v - C;
                const double f = v - C_fund;
                o.ee[i] += std::max(e, 0.0);
                o.ene[i] += std::min(e, 0.0);
                o.epe_disc[i] += d * std::max(e, 0.0);
                o.ene_disc[i] -= d * std::min(e, 0.0);
                o.epe_disc_uncollat[i] += d * std::max(v, 0.0);
                o.collateral_mean[i] += C;
                o.fund_pos_disc[i] += d * std::max(f, 0.0);
                o.fund_neg_disc[i] -= d * std::min(f, 0.0);
                f_port[i] += d * f;
                x.pos[i][s] = std::max(e, 0.0);
                x.pos_u[i][s] = std::max(v, 0.0);
            }
        }
        // funding líquido do portfólio (D > 0 sai do max: max(sum D F, 0) = D max(sum F, 0))
        for (std::size_t i = 0; i < expo.size(); ++i) {
            out.fund_pos_disc[i] += std::max(f_port[i], 0.0);
            out.fund_neg_disc[i] -= std::min(f_port[i], 0.0);
        }
    }

    const double n = static_cast<double>(N);
    for (auto& x : w) {
        NettingSetProfile& o = x.out;
        for (std::size_t i = 0; i < x.E; ++i) {
            for (auto* v : {&o.ee, &o.ene, &o.epe_disc, &o.ene_disc, &o.epe_disc_uncollat, &o.epe_disc_standalone,
                            &o.collateral_mean, &o.fund_pos_disc, &o.fund_neg_disc, &o.mean_v_disc})
                (*v)[i] /= n;
            o.pfe[i] = quantile_of(x.pos[i], cfg.quantile);
            o.pfe_uncollat[i] = quantile_of(x.pos_u[i], cfg.quantile);
        }
        o.v0 = o.mean_v_disc.empty() ? 0.0 : o.mean_v_disc[0];
        out.v0 += o.v0;
        x.pos.clear();
        x.pos_u.clear();
        out.sets.push_back(std::move(o));
    }
    for (auto* v : {&out.fund_pos_disc, &out.fund_neg_disc, &out.mean_v_disc})
        for (double& y : *v) y /= n;
    return out;
}

}  // namespace detail_xva

// -----------------------------------------------------------------------------
//  Passo 1: exposição
// -----------------------------------------------------------------------------
inline NettingSetProfile netting_set_profile(const NettingSet& ns, const Market& sim, const Market& pricing,
                                             const XvaConfig& cfg) {
    PortfolioProfile p = detail_xva::profile_sets(ns.id(), {&ns}, sim, pricing, cfg);
    return std::move(p.sets.front());
}

inline PortfolioProfile portfolio_profile(const Portfolio& pf, const Market& sim, const Market& pricing,
                                          const XvaConfig& cfg) {
    pf.validate();
    std::vector<const NettingSet*> sets;
    for (const auto& ns : pf.netting_sets()) sets.push_back(&ns);
    return detail_xva::profile_sets(pf.name(), sets, sim, pricing, cfg);
}

// -----------------------------------------------------------------------------
//  Passo 2: XVA de um netting set
// -----------------------------------------------------------------------------
struct XvaInputs {
    CreditCurve counterparty;  // crédito da contraparte (C)
    CreditCurve own;           // nosso crédito (B)
    SpreadCurve borrow;        // s_b: spread de captação sobre o CDI
    SpreadCurve lend;          // s_l: spread de aplicação sobre o CDI
    bool survival_weighting = true;  // Q_B no CVA, Q_C no DVA e Q_C Q_B no FVA
};

struct XvaResult {
    double v0 = 0.0;
    double cva = 0.0, dva = 0.0, fca = 0.0, fba = 0.0;
    // contribuição de cada intervalo [t_i, t_{i+1}) (para ver onde o XVA nasce)
    std::vector<double> t, cva_i, dva_i, fca_i, fba_i;

    double fva() const { return fca - fba; }
    double bcva() const { return cva - dva; }
    double total() const { return cva - dva + fca - fba; }  // a ser deduzido de V(0)
    double adjusted_value() const { return v0 - total(); }
};

inline XvaResult compute_xva(const NettingSetProfile& e, const XvaInputs& in) {
    XvaResult r;
    r.v0 = e.v0;
    const CreditCurve& C = in.counterparty;
    const CreditCurve& B = in.own;
    for (std::size_t i = 0; i < e.t.size(); ++i) {
        const double t0 = e.t[i];
        const double t1 = i + 1 < e.t.size() ? e.t[i + 1] : e.maturity;
        const double qc = C.survival(t0), qb = B.survival(t0);
        const double wc = in.survival_weighting ? qb : 1.0;  // nós vivos quando C quebra
        const double wb = in.survival_weighting ? qc : 1.0;  // C viva quando nós quebramos
        const double wf = in.survival_weighting ? qc * qb : 1.0;
        const double dt = t1 - t0;
        const double cva = C.lgd() * e.epe_disc[i] * C.default_prob(t0, t1) * wc;
        const double dva = B.lgd() * e.ene_disc[i] * B.default_prob(t0, t1) * wb;
        const double fca = in.borrow.at(t0) * e.fund_pos_disc[i] * wf * dt;
        const double fba = in.lend.at(t0) * e.fund_neg_disc[i] * wf * dt;
        r.t.push_back(t0);
        r.cva_i.push_back(cva);
        r.dva_i.push_back(dva);
        r.fca_i.push_back(fca);
        r.fba_i.push_back(fba);
        r.cva += cva;
        r.dva += dva;
        r.fca += fca;
        r.fba += fba;
    }
    return r;
}

// -----------------------------------------------------------------------------
//  Passo 2: XVA do portfólio
// -----------------------------------------------------------------------------
enum class FundingNetting {
    Portfolio,   // FVA sobre F_port = sum_ns F_ns (a tesouraria capta o líquido do livro)
    NettingSet,  // FVA = soma dos FVAs de cada netting set (sem compensação entre eles)
};

struct PortfolioXvaInputs {
    std::map<std::string, CreditCurve> counterparties;  // por nome de curva (NettingSet::credit_curve())
    CreditCurve own;
    SpreadCurve borrow;
    SpreadCurve lend;
    bool survival_weighting = true;
    FundingNetting funding = FundingNetting::Portfolio;
};

struct PortfolioXvaResult {
    double v0 = 0.0;
    double cva = 0.0, dva = 0.0, fca = 0.0, fba = 0.0;
    std::vector<std::string> ids;
    std::vector<XvaResult> by_set;   // cada netting set isolado (o FVA aqui é o standalone)
    double fca_standalone = 0.0, fba_standalone = 0.0;  // soma dos FCA/FBA por netting set
    std::vector<double> t, fca_i, fba_i;                 // perfil do funding do portfólio

    double fva() const { return fca - fba; }
    double fva_standalone() const { return fca_standalone - fba_standalone; }
    double funding_netting_benefit() const { return fva_standalone() - fva(); }
    double bcva() const { return cva - dva; }
    double total() const { return cva - dva + fca - fba; }
    double adjusted_value() const { return v0 - total(); }
    const XvaResult& at(const std::string& id) const {
        for (std::size_t j = 0; j < ids.size(); ++j)
            if (ids[j] == id) return by_set[j];
        throw std::out_of_range("PortfolioXvaResult: netting set inexistente " + id);
    }
};

inline PortfolioXvaResult compute_portfolio_xva(const Portfolio& pf, const PortfolioProfile& e,
                                                const PortfolioXvaInputs& in) {
    if (pf.size() != e.sets.size()) throw std::invalid_argument("compute_portfolio_xva: perfil de outro portfolio");
    PortfolioXvaResult r;
    r.v0 = e.v0;
    for (std::size_t j = 0; j < e.sets.size(); ++j) {
        const NettingSet& ns = pf.netting_sets()[j];
        if (ns.id() != e.sets[j].id) throw std::invalid_argument("compute_portfolio_xva: perfil de outro portfolio");
        const auto it = in.counterparties.find(ns.credit_curve());
        if (it == in.counterparties.end())
            throw std::invalid_argument("compute_portfolio_xva: falta a curva de credito " + ns.credit_curve() +
                                        " (netting set " + ns.id() + ")");
        const XvaResult x =
            compute_xva(e.sets[j], XvaInputs{it->second, in.own, in.borrow, in.lend, in.survival_weighting});
        r.ids.push_back(ns.id());
        r.by_set.push_back(x);
        r.cva += x.cva;
        r.dva += x.dva;
        r.fca_standalone += x.fca;
        r.fba_standalone += x.fba;
    }
    if (in.funding == FundingNetting::NettingSet) {
        r.fca = r.fca_standalone;
        r.fba = r.fba_standalone;
        return r;
    }
    const CreditCurve& B = in.own;
    for (std::size_t i = 0; i < e.t.size(); ++i) {
        const double t0 = e.t[i];
        const double t1 = i + 1 < e.t.size() ? e.t[i + 1] : e.maturity;
        const double wf = in.survival_weighting ? B.survival(t0) : 1.0;
        const double fca = in.borrow.at(t0) * e.fund_pos_disc[i] * wf * (t1 - t0);
        const double fba = in.lend.at(t0) * e.fund_neg_disc[i] * wf * (t1 - t0);
        r.t.push_back(t0);
        r.fca_i.push_back(fca);
        r.fba_i.push_back(fba);
        r.fca += fca;
        r.fba += fba;
    }
    return r;
}

}  // namespace qf::xa
