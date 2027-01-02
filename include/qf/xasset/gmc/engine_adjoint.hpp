#pragma once
// Passada 2 do híbrido: o mesmo caminho, com o peso de cada V_k(t_i).

#include <algorithm>
#include <cstdint>

#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

// Espalha os pesos de todos os trades na data i. Devolve false se nenhum tinha peso.
inline bool GenericEngine::scatter_date(Work<double>& w, PathAdjoint& pa, std::size_t i, Acc& A) const {
    const std::size_t N = sets_.size(), G = groups_.size();
    const std::uint32_t e = expo_of_node_[i];
    bool ready = false;
    for (std::size_t k = 0; k < trades_.size(); ++k) {
        const TradeC& t = trades_[k];
        if (t.maturity <= i) continue;
        Vec wt{};
        if (e != kNone) {
            wt = pa.wV[e * N + t.ns];
            wt[kFva] = pa.wF[e * n_fund_ + fund_set(t.ns)];
            for (double& x : wt) x *= t.share;
        }
        auto add = [&](const Vec& v) {
            for (std::size_t m = 0; m < kMeasures; ++m) wt[m] += v[m];
        };
        if (t.group != kNone) {
            for (std::uint32_t u : groups_[t.group].used_by[i])
                if (t.maturity > expo_[u]) add(pa.wLag[u * G + t.group]);
            if (i == 0) add(pa.wInit[t.group]);
        }
        if (wt == Vec{}) continue;
        if (t.alive != kNone)
            for (double& x : wt) x *= alive_[t.alive + i];
        if (!ready) {
            discount_factors(w, i);
            ready = true;
        }
        const std::size_t to = grad_of(t.ns);
        scatter(w, k, i, wt, A.grad[to], cfg_.vega ? &pa.vega[to] : nullptr);
    }
    return ready;
}

inline void GenericEngine::scatter_path(Work<double>& w, PathAdjoint& pa, Acc& A) const {
    for (std::size_t i = 0; i + 1 < nodes_.size(); ++i) {
        if (i) advance(w, i - 1);
        scatter_date(w, pa, i, A);
    }
}

// Com vega: do último nó para o primeiro, a partir do estado em que a passada 1 terminou
// (lnB e S de todas as datas ainda estão em w; só f é desfeito).
inline void GenericEngine::scatter_path_back(Work<double>& w, PathAdjoint& pa, Acc& A) const {
    const std::size_t N = nodes_.size(), C = mkt_.curves.size(), X = mkt_.scalars.size();
    for (std::size_t k = 0; k < trades_.size(); ++k) w.first[k] = trades_[k].f1;
    for (std::size_t i = N - 1; i-- > 0;) {
        const double dt = (nodes_[i + 1] - nodes_[i]) / double(kDaysPerYear);
        const std::size_t i0 = static_cast<std::size_t>(nodes_[i] / kDaysPerBucket), n = Mact_ - i0;
        shocks(w, i);
        for (std::size_t k = 0; k < pa.vega.size(); ++k) {
            VegaPath& p = pa.vega[k];
            Grad& g = A.grad[k];
            auto rate = [&](std::size_t base, const Vec& v, double x) {
                if (v != Vec{}) axpy4(p.f[base * Mact_ + i0], v, x), p.hot[base] = 1;
            };
            // 1. o choque e o drift do passo i, contra o adjunto de f(t_{i+1})
            for (std::size_t c = 0; c < C; ++c) {
                if (!p.hot[c]) continue;
                const Vec* bf = &p.f[c * Mact_ + i0];
                Vec* bm = &g.mu[mu_begin_[c] + mu_offset(c, i)];
                for (std::size_t d = 1; d < n; ++d) axpy4(bm[d], bf[d], dt);
                for (std::size_t q = 0; q < mkt_.curves[c].vol.size(); ++q) {
                    Vec* bs = &g.vol[vol_begin_[c] + q * Mact_];
                    const double wk = w.W[fac_curve_[c] + q];
                    for (std::size_t d = 1; d < n; ++d) axpy4(bs[d], bf[d], wk);
                }
            }
            // 2. ln B e ln S acumulam a taxa curta f[i0](t_i) no passo i
            axpy4(p.sumB, p.lnB[i + 1], 1.0);
            p.lnB[i + 1] = Vec{};
            rate(num_, p.sumB, dt);
            for (std::size_t q = 0; q < proj_.size(); ++q) {
                axpy4(p.sumBp[q], p.lnBp[q * N + i + 1], 1.0);
                p.lnBp[q * N + i + 1] = Vec{};
                rate(mkt_.base_of(proj_[q]), p.sumBp[q], dt);
            }
            for (std::size_t x = 0; x < X; ++x) {
                if (!scalar_on_[x]) continue;
                Vec& s = p.sumS[x];
                axpy4(s, p.lnS[x * N + i + 1], 1.0);
                p.lnS[x * N + i + 1] = Vec{};
                if (s == Vec{}) continue;
                axpy4(g.sig[sig_begin_[x] + seg_at_[x * N + i]], s, w.W[fac_scalar_[x]] - step_sigma(x, i) * dt);
                if (mkt_.scalars[x].drift.rate_differential) rate(mkt_.base_of(dom_[x]), s, dt), rate(mkt_.base_of(for_[x]), s, -dt);
            }
        }
        // 3. desfaz o passo
        for (std::size_t c = 0; c < C; ++c) {
            if (!curve_on_[c] || mkt_.curves[c].derived()) continue;
            increments(w, c, i, n, dt);
            double* f = w.f[c].data() + i0;
            for (std::size_t d = 1; d < n; ++d) f[d] -= w.inc[d];
        }
        // 4. os preços em t_i, e os títulos deles viram adjunto dos baldes
        for (std::size_t k = 0; k < trades_.size(); ++k)
            while (w.first[k] > trades_[k].f0 && flows_[w.first[k] - 1].pay > i) --w.first[k];
        scatter_date(w, pa, i, A);
        for (VegaPath& p : pa.vega) {
            for (std::uint32_t j : fixing_at_[i]) {  // as taxas Term fixadas aqui, com o peso de todas as datas depois
                if (p.lnR[j] == Vec{}) continue;
                axpy4(p.lnP[floats_[j].s_end], p.lnR[j], -1.0), p.bonds[slots_[floats_[j].s_end].curve] = 1;
                if (floats_[j].start > i) axpy4(p.lnP[floats_[j].s_start], p.lnR[j], 1.0), p.bonds[slots_[floats_[j].s_start].curve] = 1;
                p.lnR[j] = Vec{};
            }
            bonds_to_buckets(p, i);
        }
    }
    for (VegaPath& p : pa.vega) {
        for (std::size_t q = 0; q < proj_.size(); ++q) p.lnBp[q * N] = p.sumBp[q] = Vec{};
        p.lnB[0] = p.sumB = Vec{};
        for (std::size_t x = 0; x < X; ++x) p.lnS[x * N] = p.sumS[x] = Vec{};
        for (std::size_t c = 0; c < C; ++c)
            if (p.hot[c]) std::fill_n(p.f.begin() + static_cast<std::ptrdiff_t>(c * Mact_), Mact_, Vec{}), p.hot[c] = 0;
    }
}

// d ln P_c(t_i,T) / d f_c[j] = - (tempo do balde j dentro de [t_i,T])
inline void GenericEngine::bonds_to_buckets(VegaPath& p, std::size_t i) const {
    const std::size_t i0 = static_cast<std::size_t>(nodes_[i] / kDaysPerBucket);
    const double th = (nodes_[i] % kDaysPerBucket) / double(kDaysPerYear);
    for (std::size_t c = 0; c < mkt_.curves.size(); ++c) {
        if (!p.bonds[c]) continue;
        p.bonds[c] = 0;
        p.hot[mkt_.base_of(c)] = 1;
        std::size_t s = slot_begin_[c + 1];
        if (s == slot_begin_[c] || slots_[s - 1].node <= i) continue;
        Vec* bf = &p.f[mkt_.base_of(c) * Mact_];
        Vec beyond{};  // títulos que vencem depois do balde j
        for (std::size_t j = slots_[s - 1].bucket + 1; j-- > i0;) {
            const double lo = j == i0 ? th : 0.0;
            if (j < Mact_) axpy4(bf[j], beyond, -(1.0 / 12.0 - lo));
            for (; s > slot_begin_[c] && slots_[s - 1].bucket == j && slots_[s - 1].node > i; --s) {
                Vec& v = p.lnP[s - 1];
                if (j < Mact_) axpy4(bf[j], v, -(slots_[s - 1].theta - lo));
                axpy4(beyond, v, 1.0);
                v = Vec{};
            }
        }
    }
}

}  // namespace qf::xa::gmc
