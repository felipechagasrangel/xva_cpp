#pragma once
// Sorteio, choques, avanço das curvas e fatores de desconto. T = double ou aad::Number: só a soma do incremento vai para a fita.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <type_traits>
#include <vector>

#include "qf/rng.hpp"
#include "qf/xasset/lookback_formula.hpp"
#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

template <class T>
void GenericEngine::draw(Work<T>& w, std::size_t scenario) const {
    const std::size_t path = cfg_.antithetic ? scenario / 2 : scenario;
    if (cfg_.stable_draws)
        stable_normals(path, w.z);
    else
        PathRng(cfg_.seed).gaussians(path, w.z);
    if (cfg_.antithetic && scenario % 2)
        for (double& x : w.z) x = -x;
    if (w.lnU.empty()) return;
    // Um por passo, preso ao dia em que o passo começa e igual nos dois cenários do par: não mexe nos outros sorteios
    const std::size_t steps = nodes_.size() - 1, C = 2 * mkt_.scalars.size();
    std::vector<double> e(C);
    for (std::size_t i = 0; i < steps; ++i) {
        PathRng(cfg_.seed + 0x9E3779B97F4A7C15ull * ((1ull << 33) + static_cast<std::uint64_t>(nodes_[i]))).gaussians(path, e);
        for (std::size_t c = 0; c < C; ++c) w.lnU[c * steps + i] = std::log(aad::normal_cdf(e[c]));
    }
}

// z[fator][passo] já correlacionado. O browniano do cenário é uma função fixa dos dias: o choque de
// cada mês tem a sua sequência, e os dias do meio saem por ponte browniana numa árvore binária fixa
// (0-21, 11, 6, 16, ...; o 11 é o nó do MPOR de 10 dias). A grade só escolhe em que dias olhar, então mudar a grade não o altera.
inline void GenericEngine::stable_normals(std::size_t path, std::vector<double>& z) const {
    constexpr int D = kDaysPerBucket;
    const std::size_t steps = nodes_.size() - 1, F = n_draw_;
    std::vector<double> e(n_all_), B((D + 1) * F);  // B[dia do mês][fator], em unidades de dia^(1/2)
    std::array<bool, D + 1> have{};
    auto add_normals = [&](std::uint64_t stream, double sd, double* out) {
        PathRng(cfg_.seed + 0x9E3779B97F4A7C15ull * (stream + 1)).gaussians(path, e);
        for (std::size_t a = 0; a < F; ++a) {
            const double* l = &Lall_[in_all_[a] * n_all_];
            double s = 0.0;
            for (std::size_t b = 0; b <= in_all_[a]; ++b) s += l[b] * e[b];
            out[a] += sd * s;
        }
    };
    for (std::size_t i = 0; i < steps;) {
        const int start = nodes_[i];  // começo de mês: sempre é um nó
        std::fill(B.begin(), B.end(), 0.0);
        have.fill(false);
        have[0] = have[D] = true;
        add_normals(static_cast<std::uint64_t>(start / D), std::sqrt(double(D)), &B[D * F]);
        for (; i < steps && nodes_[i] < start + D; ++i) {
            const int from = nodes_[i] - start, to = nodes_[i + 1] - start;
            for (int lo = 0, hi = D; !have[to];) {
                const int mid = (lo + hi + 1) / 2;
                if (!have[mid]) {
                    const double u = double(mid - lo) / (hi - lo);
                    for (std::size_t a = 0; a < F; ++a) B[mid * F + a] = (1.0 - u) * B[lo * F + a] + u * B[hi * F + a];
                    add_normals((1ull << 32) + static_cast<std::uint64_t>(start + mid), std::sqrt((mid - lo) * (1.0 - u)), &B[mid * F]);
                    have[mid] = true;
                }
                (to < mid ? hi : lo) = mid;
            }
            const double sdt = std::sqrt(double(to - from));
            for (std::size_t a = 0; a < F; ++a) z[a * steps + i] = (B[to * F + a] - B[from * F + a]) / sdt;
        }
    }
}

inline void GenericEngine::start(Work<double>& w, const State& s) const {
    for (std::size_t c = 0; c < mkt_.curves.size(); ++c) {
        if (!curve_on_[c]) continue;
        auto& dst = mkt_.curves[c].derived() ? w.spread[c] : w.f[c];
        dst.assign(s.curve[c].begin(), s.curve[c].begin() + static_cast<std::ptrdiff_t>(Mact_));
    }
    for (std::size_t x = 0; x < mkt_.scalars.size(); ++x)
        if (scalar_on_[x]) w.lnS[x] = std::log(s.scalar[x]);
    reset(w);
}

template <class T>
void GenericEngine::reset(Work<T>& w) const {
    w.lnB[0] = T(0.0);
    for (std::size_t p = 0; p < proj_.size(); ++p) w.lnBp[p * nodes_.size()] = T(0.0);
    for (std::size_t x = 0; x < mkt_.scalars.size(); ++x)
        if (scalar_on_[x]) w.S[x * nodes_.size()] = aad::exp(w.lnS[x]);
    for (std::size_t b = 0; b < lookbacks_.size(); ++b) {
        const LookbackState& q = lookbacks_[b];
        const bool seen = q.extreme > 0.0 && q.side() * (std::log(q.extreme) - value_of(w.lnS[q.x])) > 0.0;
        w.peak[b * nodes_.size()] = seen ? T(std::log(q.extreme)) : w.lnS[q.x];
        w.peak_at[b * nodes_.size()] = seen ? kNone : 0;
    }
    for (std::size_t k = 0; k < trades_.size(); ++k) w.first[k] = trades_[k].f0;
}

template <class T>
T GenericEngine::short_rate(const Work<T>& w, std::size_t c, std::size_t b) const {
    if (!mkt_.curves[c].derived()) return w.f[c][b];
    return w.f[mkt_.base_of(c)][b] + w.spread[c][b];
}

template <class T>
void GenericEngine::shocks(Work<T>& w, std::size_t i) const {  // W = L z do passo i
    const std::size_t steps = nodes_.size() - 1;
    const double sdt = std::sqrt((nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear));
    for (std::size_t a = 0; a < n_draw_; ++a) {
        const double* l = &L_[a * n_draw_];
        double s = 0.0;
        for (std::size_t b = 0; b <= a; ++b) s += l[b] * w.z[b * steps + i];
        w.W[a] = s * sdt;
    }
}

// inc[d] = mu[d] dt + sum_k s[k][d] W_k, d = 1..n-1, da curva c
template <class T>
void GenericEngine::increments(Work<T>& w, std::size_t c, std::size_t i, std::size_t n, double dt) const {
    const auto& cv = mkt_.curves[c];
    double* inc = w.inc.data();
    const double* mu = mu_[c].data() + mu_offset(c, i);
    for (std::size_t d = 1; d < n; ++d) inc[d] = mu[d] * dt;
    for (std::size_t k = 0; k < cv.vol.size(); ++k) {
        const double wk = w.W[fac_curve_[c] + k];
        const double* v = cv.vol[k].data();
        for (std::size_t d = 1; d < n; ++d) inc[d] += v[d] * wk;
    }
}

// nó i -> nó i + 1. Os dois estão no mesmo balde (os inícios de mês são nós).
template <class T>
void GenericEngine::advance(Work<T>& w, std::size_t i) const {
    const double dt = (nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear);
    const std::size_t i0 = static_cast<std::size_t>(nodes_[i] / kDaysPerBucket);
    shocks(w, i);
    w.lnB[i + 1] = w.lnB[i] + w.f[num_][i0] * dt;
    for (std::size_t p = 0; p < proj_.size(); ++p) {
        T* b = &w.lnBp[p * nodes_.size() + i];
        b[1] = b[0] + short_rate(w, proj_[p], i0) * dt;
    }
    for (std::size_t x = 0; x < mkt_.scalars.size(); ++x) {
        if (!scalar_on_[x]) continue;
        const auto& sc = mkt_.scalars[x];
        const double sigma = step_sigma(x, i);
        T c((sc.drift.mu - 0.5 * sigma * sigma) * dt + sigma * w.W[fac_scalar_[x]]);
        if constexpr (std::is_same_v<T, aad::Number>)
            if (w.tv) {
                const T& v = w.tv->vol.sigma[x][seg_at_[x * nodes_.size() + i]];
                c = (sc.drift.mu - 0.5 * v * v) * dt + v * w.W[fac_scalar_[x]];
            }
        if (sc.drift.rate_differential && !sc.zero_drift)
            w.lnS[x] += (short_rate(w, dom_[x], i0) - short_rate(w, for_[x], i0)) * dt + c;
        else
            w.lnS[x] += c;
        w.S[x * nodes_.size() + i + 1] = aad::exp(w.lnS[x]);
    }
    for (std::size_t b = 0; b < lookbacks_.size(); ++b)
        if (i < lookbacks_[b].end) {
            const std::size_t at = b * nodes_.size() + i;
            const T here = peak_step(w, lookbacks_[b], i);
            const bool beats = lookbacks_[b].side() * (value_of(here) - value_of(w.peak[at])) > 0.0;
            w.peak[at + 1] = beats ? here : w.peak[at];
            w.peak_at[at + 1] = beats ? static_cast<std::uint32_t>(i + 1) : w.peak_at[at];
        }
    for (std::size_t b = 0; b < barriers_.size(); ++b)
        if (i < barriers_[b].end) {
            const T& before = w.alive[b * nodes_.size() + i];
            w.alive[b * nodes_.size() + i + 1] = value_of(before) > 0.0 ? T(before * no_touch_step(w, barriers_[b], i)) : T(0.0);
        }
    const std::size_t n = Mact_ - i0;
    for (std::size_t c = 0; c < mkt_.curves.size(); ++c) {
        if (!curve_on_[c] || mkt_.curves[c].derived()) continue;
        T* f = w.f[c].data() + i0;
        if constexpr (std::is_same_v<T, aad::Number>)
            if (w.tv) {
                const std::size_t at = mu_offset(c, i);
                for (std::size_t d = 1; d < n; ++d) {
                    T inc = w.tv->mu[c][at + d] * dt;
                    for (std::size_t k = 0; k < mkt_.curves[c].vol.size(); ++k)
                        inc += w.tv->vol.curve[c][k][d] * w.W[fac_curve_[c] + k];
                    f[d] = f[d] + inc;
                }
                continue;
            }
        increments(w, c, i, n, dt);
        const double* inc = w.inc.data();
        for (std::size_t d = 1; d < n; ++d) f[d] = f[d] + inc[d];
    }
}

// Fatores de desconto distintos em t_i: somas acumuladas 1x por curva, depois O(1) por título
template <class T>
void GenericEngine::discount_factors(Work<T>& w, std::size_t i) const {
    const std::size_t i0 = static_cast<std::size_t>(nodes_[i] / kDaysPerBucket);
    const double th = (nodes_[i] % kDaysPerBucket) / double(kDaysPerYear), h = 1.0 / 12.0;
    for (std::size_t c = 0; c < mkt_.curves.size(); ++c) {
        std::size_t s = slot_begin_[c];
        const std::size_t e = slot_begin_[c + 1];
        while (s < e && slots_[s].node <= i) ++s;
        if (s == e) continue;
        const bool der = mkt_.curves[c].derived();
        const T* f = w.f[mkt_.base_of(c)].data();
        const T* sp = der ? w.spread[c].data() : nullptr;
        auto fw = [&](std::size_t j) -> T { return der ? f[j] + sp[j] : f[j]; };
        const std::size_t top = slots_[e - 1].bucket;
        w.cum[i0] = th > 0.0 ? -(fw(i0) * th) : T(0.0);  // int a partir de t_i, não do início do balde
        for (std::size_t j = i0; j < top; ++j) w.cum[j + 1] = w.cum[j] + fw(j) * h;
        for (; s < e; ++s) {
            const Slot& q = slots_[s];
            w.df[s] = q.theta > 0.0 ? aad::exp(-(w.cum[q.bucket] + fw(q.bucket) * q.theta))
                                    : aad::exp(-w.cum[q.bucket]);
        }
    }
}

}  // namespace qf::xa::gmc
