#pragma once
// Barreira, lookback e americana: preço e reverso.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <type_traits>
#include <vector>

#include "qf/xasset/american_formula.hpp"
#include "qf/xasset/barrier_formula.hpp"
#include "qf/xasset/lookback_formula.hpp"
#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

// Probabilidade de não tocar entre os nós i e i + 1, dadas as duas pontas: 1 - exp( -2 a b / (sigma^2 dt) ), a e b as
// distâncias em ln até a barreira. É exata: dentro do passo o câmbio é um browniano. grad: d/d ln S_i, d/d ln S_{i+1}, d/d sigma
template <class T>
T GenericEngine::no_touch_step(const Work<T>& w, const BarrierState& q, std::size_t i, double* grad) const {
    const T *S = &w.S[q.x * nodes_.size()];
    const double s = q.side(), dt = (nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear);
    const T sig = [&]() -> T {
        if constexpr (std::is_same_v<T, aad::Number>)
            if (w.tv) return w.tv->vol.sigma[q.x][seg_at_[q.x * nodes_.size() + i]];
        return T(step_sigma(q.x, i));
    }();
    const T shift = q.daily ? T(sig * barrier::kDailyShift) : T(0.0);
    auto level = [&](std::size_t n) { return q.american ? w.edge[(&q - barriers_.data()) * nodes_.size() + n] : T(q.lnH); };
    const T a = (level(i) - aad::log(S[i])) * s + shift, b = (level(i + 1) - aad::log(S[i + 1])) * s + shift;
    if (value_of(a) <= 0.0 || value_of(b) <= 0.0) return T(0.0);
    const T e = aad::exp(T(a * b * (-2.0 / dt) / (sig * sig)));
    if (grad) {
        const double k = 2.0 / (dt * value_of(sig) * value_of(sig)), A = value_of(a), B = value_of(b), E = value_of(e);
        grad[0] = -s * E * k * B, grad[1] = -s * E * k * A;
        grad[2] = E * k * ((q.daily ? barrier::kDailyShift : 0.0) * (A + B) - 2.0 * A * B / value_of(sig));
    }
    return 1.0 - e;
}

// A opção com barreira, ou a americana, em t_i, com P e F prontos. `sigma`: vol do ativo que apreça em t_i, para o deslocamento
// do fixing diário. `spot`: a variância até o fixing só do ativo, sem a dos juros
template <class T>
T GenericEngine::barrier_value(const Work<T>& w, const Flow& f, std::size_t i, const T& P, const T& F, const T& v, const T& sigma, const T& spot) const {
    const BarrierState& q = barriers_[f.bar];
    const T& alive = w.alive[f.bar * nodes_.size() + i];
    if (q.american) {  // o exercício paga com o mesmo atraso do vencimento
        if (value_of(alive) <= 0.0) return T(0.0);
        const T& fix = w.df[f.s_dom];
        return alive * P / fix * american::value<T>(aad::log(w.S[f.x * nodes_.size() + i]), aad::log(F), aad::log(fix), spot, v, f.strike, f.w) * f.a;
    }
    T out(0.0);
    if (value_of(alive) > 0.0) {
        const T lnH = std::log(f.level) + (q.daily ? T(sigma * (q.side() * barrier::kDailyShift)) : T(0.0));
        out = alive * barrier::alive_payoff<T>(aad::log(w.S[f.x * nodes_.size() + i]), aad::log(F), lnH, v, f.strike, f.w, q.up);
    }
    if (!q.in) return P * out * f.a;
    const T sd = aad::sqrt(v), d1 = aad::log(T(F / f.strike)) / sd + 0.5 * sd;
    return P * ((F * aad::normal_cdf(T(d1 * f.w)) - f.strike * aad::normal_cdf(T((d1 - sd) * f.w))) * f.w - out) * f.a;
}

// ln do extremo no passo i, sorteado da distribuição exata dadas as duas pontas (ponte browniana):
//     máximo = ( a + b + sqrt( (a - b)^2 - 2 sigma^2 dt ln U ) ) / 2
// Com fixing diário, encolhe pelo deslocamento de Broadie-Glasserman-Kou, sem ficar aquém das pontas. grad: a, b, sigma
template <class T>
T GenericEngine::peak_step(const Work<T>& w, const LookbackState& q, std::size_t i, double* grad) const {
    const T *S = &w.S[q.x * nodes_.size()];
    const double s = q.side(), dt = (nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear), lnU = w.lnU[(2 * q.x + (q.max ? 1 : 0)) * (nodes_.size() - 1) + i];
    const T sig = [&]() -> T {
        if constexpr (std::is_same_v<T, aad::Number>)
            if (w.tv) return w.tv->vol.sigma[q.x][seg_at_[q.x * nodes_.size() + i]];
        return T(step_sigma(q.x, i));
    }();
    const T a = aad::log(S[i]), b = aad::log(S[i + 1]);
    const bool last = s * (value_of(b) - value_of(a)) > 0.0;
    if (grad) grad[0] = last ? 0.0 : 1.0, grad[1] = last ? 1.0 : 0.0, grad[2] = 0.0;
    if (q.daily && nodes_[i + 1] - nodes_[i] == 1) return last ? b : a;
    const T d = a - b, root = aad::sqrt(T(d * d - sig * sig * (2.0 * dt * lnU)));
    T m = (a + b + root * s) * 0.5;
    if (q.daily) {
        m = m - sig * (s * barrier::kDailyShift);
        if (s * (value_of(m) - value_of(last ? b : a)) <= 0.0) return last ? b : a;
    }
    if (grad) {
        const double k = s * value_of(d) / value_of(root);
        grad[0] = 0.5 * (1.0 + k), grad[1] = 0.5 * (1.0 - k);
        grad[2] = -s * dt * lnU * value_of(sig) / value_of(root) - (q.daily ? s * barrier::kDailyShift : 0.0);
    }
    return m;
}

// ln do extremo que vale para o fluxo f no nó i, na escala do câmbio simulado
template <class T>
T GenericEngine::peak_of(const Work<T>& w, const Flow& f, std::size_t i) const {
    const std::size_t at = f.look * nodes_.size() + i;
    if (f.phi == kNone) return w.peak[at];
    const std::uint32_t j = w.peak_at[at];
    const double seen = f.phi0 == kNone || j == kNone ? 1.0 : phi_[f.phi0 + j];
    return w.peak[at] + std::log(seen / phi_[f.phi + i]);
}

// Quem manda no extremo: 0 o guardado, 1 o câmbio do nó (um salto pode tê-lo levado além), 2 o strike
inline int GenericEngine::peak_wins(double lnM, double lnS, const Flow& f, const LookbackState& q) const {
    const double s = q.side(), a = s * lnM, b = s * lnS;
    if (!q.floating && s * std::log(f.strike) >= std::max(a, b)) return 2;
    return b > a ? 1 : 0;
}

template <class T>
T GenericEngine::lookback_value(const Work<T>& w, const Flow& f, std::size_t i, const T& P, const T& F, const T& v, const T& sigma) const {
    const LookbackState& q = lookbacks_[f.look];
    const double s = q.side();
    const T lnM = peak_of(w, f, i), lnS = aad::log(w.S[f.x * nodes_.size() + i]);
    const int who = peak_wins(value_of(lnM), value_of(lnS), f, q);
    const T lnL = who == 2 ? T(std::log(f.strike)) : who == 1 ? lnS : lnM;
    const T shift = q.daily ? T(sigma * (s * barrier::kDailyShift)) : T(0.0);
    const T more = lookback::beyond<T>(lnS, aad::log(F), T(lnL + shift), v, s) * aad::exp(T(-shift));
    const T known = who == 2 ? T(0.0) : q.floating ? T(aad::exp(lnL) - F) : T(aad::exp(lnL) - f.strike);
    return P * (known * s + more) * f.a;
}

// Depois do fixing: tudo conhecido
template <class T>
T GenericEngine::lookback_known(const Work<T>& w, const Flow& f) const {
    const LookbackState& q = lookbacks_[f.look];
    const T& S = w.S[f.x * nodes_.size() + f.fix];
    const T lnM = peak_of(w, f, f.fix);
    const int who = peak_wins(value_of(lnM), std::log(value_of(S)), f, q);
    if (who == 2 || (who == 1 && q.floating)) return T(0.0);
    return ((who == 1 ? S : T(aad::exp(lnM))) - (q.floating ? S : T(f.strike))) * q.side();
}

// Fronteira de exercício das americanas em cada nó, com a curva e as vols de HOJE, igual em todos os cenários. Exercer um
// pouco fora do ponto ótimo muda o preço só em segunda ordem. O CVA muda em primeira: exercer antes encurta a exposição.
// Por isso ela é refeita em cada bump, e o adjunto a carrega (Acc::edge). rate(c, j): forward do balde j; var(x, d0, d1)
template <class T, class Rate, class Var>
std::vector<T> GenericEngine::exercise_edges(Rate&& rate, Var&& var) const {
    std::vector<T> out(std::any_of(barriers_.begin(), barriers_.end(), [](const auto& q) { return q.american; }) ? barriers_.size() * nodes_.size() : 0, T(0.0));
    for (std::size_t b = 0; b < barriers_.size(); ++b) {
        const auto& q = barriers_[b];
        if (!q.american) continue;
        const Flow& f = flows_[q.flow];
        T lnP(0.0), lnQ(0.0);  // do nó i até o fixing
        for (std::uint32_t i = q.end; i-- > 0;) {
            const std::size_t j = static_cast<std::size_t>(nodes_[i] / kDaysPerBucket);  // os inícios de mês são nós
            const double dt = (nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear);
            lnP = lnP - rate(dom_[q.x], j) * dt, lnQ = lnQ - rate(for_[q.x], j) * dt;
            const T g = lnQ - lnP;
            const bool early = american::early(-value_of(lnP), value_of(g), f.w);
            const std::size_t at = b * nodes_.size();
            if (i + 1 == q.end) out[at + q.end] = early ? american::boundary_end<T>(g, lnP, q.K, f.w) : T(f.w * 1e3);
            out[at + i] = early ? american::boundary_of<T>(g, lnP, T(var(q.x, nodes_[i], nodes_[q.end]) * f.vs), q.K, f.w) : T(f.w * 1e3);
        }
    }
    return out;
}

inline std::vector<double> GenericEngine::exercise_edges(const State& s) const {
    return exercise_edges<double>([&](std::size_t c, std::size_t j) { return s.curve[mkt_.base_of(c)][j] + (mkt_.curves[c].derived() ? s.curve[c][j] : 0.0); },
                                  [&](std::size_t x, int a, int b) { return price_variance(x, a, b); });
}

inline void GenericEngine::compile_exercise() {
    for (std::uint32_t j = 0; j < flows_.size(); ++j)
        if (flows_[j].bar != kNone) barriers_[flows_[j].bar].flow = j;
    edge_ = exercise_edges(state());
}

// Adjunto da fronteira -> G_c(nó) = integral da forward de hoje até o nó, e vol por faixa
inline void GenericEngine::exercise_adjoint(const State& s, const std::vector<Vec>& bedge, std::vector<Vec>& G, std::vector<Vec>* bsig) const {
    using D = barrier::DualN<3>;
    const std::size_t N = nodes_.size();
    auto rate = [&](std::size_t c, std::size_t j) { return s.curve[mkt_.base_of(c)][j] + (mkt_.curves[c].derived() ? s.curve[c][j] : 0.0); };
    for (std::size_t b = 0; b < barriers_.size(); ++b) {
        const auto& q = barriers_[b];
        if (!q.american) continue;
        const Flow& f = flows_[q.flow];
        double lnP = 0.0, lnQ = 0.0;
        auto put = [&](std::uint32_t i, std::uint32_t at, const D& o) {
            const Vec& w = bedge[b * N + at];
            const double dP = o.d[1] - o.d[0], dQ = o.d[0];  // ln P = G(i) - G(fixing)
            axpy4(G[dom_[q.x] * N + i], w, dP), axpy4(G[dom_[q.x] * N + q.end], w, -dP);
            axpy4(G[for_[q.x] * N + i], w, dQ), axpy4(G[for_[q.x] * N + q.end], w, -dQ);
            if (bsig) vol_pieces(q.x, nodes_[i], nodes_[q.end], [&](std::size_t k, double tau) { axpy4((*bsig)[sig_begin_[q.x] + k], w, o.d[2] * f.vs * 2.0 * sg_[sig_begin_[q.x] + k] * tau); });
        };
        for (std::uint32_t i = q.end; i-- > 0;) {
            const std::size_t j = static_cast<std::size_t>(nodes_[i] / kDaysPerBucket);
            const double dt = (nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear);
            lnP -= rate(dom_[q.x], j) * dt, lnQ -= rate(for_[q.x], j) * dt;
            if (!american::early(-lnP, lnQ - lnP, f.w)) continue;
            const D g = D::input(lnQ - lnP, 0), p = D::input(lnP, 1), v = D::input(variance(q.x, nodes_[i], nodes_[q.end]) * f.vs, 2);
            if (i + 1 == q.end) put(i, q.end, american::boundary_end<D>(g, p, q.K, f.w));
            put(i, i, american::boundary_of<D>(g, p, v, q.K, f.w));
        }
    }
}

inline double GenericEngine::price_sigma(std::size_t x, std::size_t i) const {  // a vol do ativo que apreça, no passo i
    const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_;
    return !mkt_.pricing ? step_sigma(x, i) : pm.scalars[x].sigma(pm.scalars[x].vol_steps() == 1 ? 0 : pm.scalars[x].vol_shape.bucket(node_time(i)));
}

// Reverso da lookback. O extremo depende só das duas pontas do passo em que ele aconteceu
template <class DlnP, class DlnS, class Dlag, class Dsig, class Dvar>
void GenericEngine::scatter_lookback(Work<double>& w, const Flow& f, std::size_t i, DlnP&& dlnP, DlnS&& dlnS, Dlag&& dlag, Dsig&& dsig, Dvar&& dvar) const {
    const LookbackState& q = lookbacks_[f.look];
    const std::size_t N = nodes_.size(), at = std::min<std::size_t>(i, f.fix);
    const double s = q.side(), P = w.df[f.s_pay], S = w.S[f.x * N + at], lnM = peak_of(w, f, at);
    const int who = peak_wins(lnM, std::log(S), f, q);
    double dM = 0.0;  // em ln do extremo
    if (i >= f.fix) {
        dlnP(f.s_pay, P * lookback_known(w, f) * f.a);
        if (who == 2) return;
        dM = P * f.a * s * (who == 1 ? S : std::exp(lnM));
        if (q.floating) dlnS(f.x, f.fix, -P * f.a * s * S);
    } else {
        using barrier::Dual;
        const double F = forward_of(w, f, i), v = (f.fwd != kNone ? forwards_[f.fwd].var[i] : variance(f.x, nodes_[i], nodes_[f.fix])) * f.vs, k = P * f.a;
        const double lnL = who == 2 ? std::log(f.strike) : who == 1 ? std::log(S) : lnM, shift = q.daily ? s * barrier::kDailyShift * step_sigma(f.x, i) : 0.0, back = std::exp(-shift);
        const Dual o = lookback::beyond<Dual>(Dual::input(std::log(S), 0), Dual::input(std::log(F), 1), Dual::input(lnL + shift, 2), Dual::input(v, 3), s);
        const double known = who == 2 ? 0.0 : s * (std::exp(lnL) - (q.floating ? F : f.strike)), dF = k * (back * o.d[1] - (q.floating ? s * F : 0.0));
        dlnP(f.s_pay, k * (known + back * o.v)), dlnS(f.x, i, k * back * o.d[0] + dF), dvar(k * back * o.d[3]);
        if (q.daily) dsig(seg_at_[f.x * N + i], k * back * (o.d[2] - o.v) * s * barrier::kDailyShift);
        if (f.fx) dlnP(f.s_for, dF), dlnP(f.s_dom, -dF), dlag(f.lag, 0, -dF);
        if (who != 2) dM = k * (s * std::exp(lnL) + back * o.d[2]);
    }
    if (dM == 0.0) return;
    const std::uint32_t j = w.peak_at[f.look * N + at];
    if (who == 1) dlnS(f.x, at, dM);
    else if (j == 0) dlnS(f.x, 0, dM);
    else if (j != kNone) {
        double g[3];
        peak_step(w, q, j - 1, g);
        dlnS(f.x, j - 1, dM * g[0]), dlnS(f.x, j, dM * g[1]), dsig(seg_at_[f.x * N + j - 1], dM * g[2]);
    }
}

// Reverso da opção com barreira. A probabilidade de estar viva depende do câmbio em todos os nós até aqui
template <class DlnP, class DlnS, class Dlag, class Dsig, class Dvar, class Dedge>
void GenericEngine::scatter_barrier(Work<double>& w, const Flow& f, std::size_t i, DlnP&& dlnP, DlnS&& dlnS, Dlag&& dlag, Dsig&& dsig, Dvar&& dvar, Dedge&& dedge) const {
    const BarrierState& q = barriers_[f.bar];
    const std::size_t N = nodes_.size(), at = std::min<std::size_t>(i, f.fix);
    const double alive = w.alive[f.bar * N + at], P = w.df[f.s_pay], sign = q.in ? -1.0 : 1.0;
    double dq = 0.0;  // dV / d alive
    if (i >= f.fix) {
        const double s = w.S[f.x * N + f.fix], pay = (s - f.strike) * f.w, live = q.in ? 1.0 - alive : alive;
        if (pay <= 0.0) return;
        dlnP(f.s_pay, P * pay * live * f.a), dlnS(f.x, f.fix, P * s * f.w * live * f.a);
        dq = sign * P * pay * f.a;
    } else {
        const double F = forward_of(w, f, i), v = (f.fwd != kNone ? forwards_[f.fwd].var[i] : variance(f.x, nodes_[i], nodes_[f.fix])) * f.vs;
        double V = 0.0, dF = 0.0, dS = 0.0, dv = 0.0;
        if (q.american) {
            if (alive <= 0.0) return;
            using D5 = barrier::DualN<5>;
            const double fix = w.df[f.s_dom];
            const D5 o = american::value<D5>(D5::input(std::log(w.S[f.x * N + i]), 0), D5::input(std::log(F), 1), D5::input(std::log(fix), 2), D5::input(variance(f.x, nodes_[i], nodes_[f.fix]) * f.vs, 3), D5::input(v, 4), f.strike, f.w);
            dq = P / fix * f.a * o.v, V = dq * alive;
            const double k = P / fix * f.a * alive;
            dS = k * o.d[0], dF = k * o.d[1], dv = k * o.d[4];
            vol_pieces(f.x, nodes_[i], nodes_[f.fix], [&](std::size_t b, double tau) { dsig(b, k * o.d[3] * f.vs * 2.0 * sg_[sig_begin_[f.x] + b] * tau); });
            dlnP(f.s_dom, k * o.d[2] - V);
        } else if (alive > 0.0) {
            using barrier::Dual;
            const double lnH = std::log(f.level) + (q.daily ? q.side() * barrier::kDailyShift * step_sigma(f.x, i) : 0.0);
            const Dual o = barrier::alive_payoff<Dual>(Dual::input(std::log(w.S[f.x * N + i]), 0), Dual::input(std::log(F), 1), Dual::input(lnH, 2), Dual::input(v, 3), f.strike, f.w, q.up);
            const double k = sign * P * f.a;
            dq = k * o.v, V = dq * alive;
            dS = k * alive * o.d[0], dF = k * alive * o.d[1], dv = k * alive * o.d[3];
            if (q.daily) dsig(seg_at_[f.x * N + i], k * alive * o.d[2] * q.side() * barrier::kDailyShift);
        }
        if (q.in) {
            const double sd = std::sqrt(v), d1 = std::log(F / f.strike) / sd + 0.5 * sd, g = P * F * aad::normal_cdf(d1 * f.w) * f.a * f.w;
            V += g - P * f.strike * aad::normal_cdf((d1 - sd) * f.w) * f.a * f.w, dF += g;
            dv += P * F * std::exp(-0.5 * d1 * d1) * 0.3989422804014327 / (2.0 * sd) * f.a;
        }
        dlnP(f.s_pay, V), dlnS(f.x, i, dS + dF), dvar(dv);
        if (f.fx) dlnP(f.s_for, dF), dlnP(f.s_dom, -dF), dlag(f.lag, 0, -dF);
    }
    if (dq == 0.0 || alive <= 0.0) return;
    for (std::size_t m = 0; m < at; ++m) {
        double g[3];
        const double e = dq * alive / no_touch_step(w, q, m, g);
        if (g[0] == 0.0 && g[1] == 0.0) continue;  // longe da barreira
        dlnS(f.x, m, e * g[0]), dlnS(f.x, m + 1, e * g[1]);
        if (q.american) dedge(m, -e * g[0]), dedge(m + 1, -e * g[1]);
        dsig(seg_at_[f.x * N + m], e * g[2]);
    }
}

}  // namespace qf::xa::gmc
