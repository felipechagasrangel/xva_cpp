#pragma once
// O que os juros somam às opções com vários fixings, e o atraso do fixing (RateCov).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

inline auto GenericEngine::cov_setup(const GenericMarket& mkt, const RateCov& q) const -> CovSetup {
    CovSetup o;
    std::vector<LogTerm> t;
    for (auto x : q.assets) t.push_back({1.0, 0, true, kNone, x});
    o.cf = convexity_factors(mkt, t);
    for (const auto& u : t) o.as.push_back(o.cf.of(u));
    o.K = mkt.curves[o.cf.num].vol.size();
    // perfis: 0 a_j, 1 A_j, 2 a_L, do ativo 0; +3, do ativo 1; +6, do ativo 0 menos o 1; kLagProfile: n_T - n_j
    if (q.kind == FlowKind::Scalar) o.form = {{{0, kLagProfile}}};
    else if (q.kind == FlowKind::Asian) o.form = {{{0, 1}}, {{0, 2}}, {{2, 2}}};
    else if (q.kind == FlowKind::Ratio) o.form = {{{6, 7}}, {{6, 5}}, {{5, 5}}};
    else o.form = {{{0, 1}}, {{3, 4}}, {{0, 4}, {3, 1}}};
    o.form.resize(q.channels());
    return o;
}

// Carga dos fatores de juros em ln do forward para o dia d, no passo m: v[k] (numerário) e v[K..] (estrangeira de cada ativo)
template <class Put>
void GenericEngine::cov_loads(const GenericMarket& mkt, const CovSetup& s, std::size_t m, int d, Put&& put) const {
    const int gap = d / kDaysPerBucket - nodes_[m] / kDaysPerBucket;
    if (gap <= 0) return;
    const double th = (d % kDaysPerBucket) / double(kDaysPerYear);
    for (std::size_t k = 0; k < s.K; ++k) put(k, s.cf.num, k, static_cast<std::size_t>(gap), th, 1.0);
    for (const auto* a : s.as)
        for (std::size_t k = 0; k < mkt.curves[a->fgn].vol.size(); ++k) put(a->off + k, a->fgn, k, static_cast<std::size_t>(gap), th, -1.0);
}

inline double GenericEngine::cov_sign(const CovSetup& s, std::size_t profile, std::size_t f) const {  // peso do fator f no perfil
    const std::size_t who = profile / 3;
    auto has = [&](std::size_t a) { return f < s.K || (f >= s.as[a]->off && f <= s.as[a]->spot); };
    if (who < 2) return has(who) ? 1.0 : 0.0;
    if (profile == kLagProfile) return f < s.K ? 1.0 : 0.0;
    return f < s.K ? 0.0 : has(0) ? 1.0 : -1.0;  // na razão, a curva do numerário se cancela
}

template <class T>
T GenericEngine::cov_sigma(const GenericMarket& mkt, const VolSet<T>& vs, std::size_t x, std::size_t m) const {
    return vs.sigma[x][&mkt == &mkt_ ? seg_at_[x * nodes_.size() + m] : mkt.scalars[x].vol_steps() == 1 ? 0 : mkt.scalars[x].vol_shape.bucket(node_time(m))];
}

template <class T>
std::vector<T> GenericEngine::rate_cov(const GenericMarket& mkt, const RateCov& q, const VolSet<T>& vs) const {
    const CovSetup s = cov_setup(mkt, q);
    const std::size_t n = q.day.size(), F = s.cf.F, C = q.channels();
    std::map<std::size_t, std::vector<std::vector<T>>> S;
    S.emplace(s.cf.num, cumulate(vs.curve[s.cf.num]));
    for (const auto* a : s.as) if (!S.count(a->fgn)) S.emplace(a->fgn, cumulate(vs.curve[a->fgn]));
    std::vector<T> out(C * q.end * n, T(0.0)), one(F), tail(F), avg(F), last(F), sig(F), gap(F);
    const bool lag = q.kind == FlowKind::Scalar;
    std::vector<char> spot(F, 0);
    for (const auto* a : s.as) spot[a->spot] = 1;
    auto fill = [&](std::size_t m, int d, std::vector<T>& v) {
        std::fill(v.begin(), v.end(), T(0.0));
        cov_loads(mkt, s, m, d, [&](std::size_t f, std::size_t c, std::size_t k, std::size_t gap, double th, double sign) {
            v[f] = S.at(c)[k][gap - 1] * (sign / 12.0);
            if (th > 0.0) v[f] += vs.curve[c][k][gap] * (sign * th);
        });
    };
    for (std::size_t m = q.end; m-- > 0;) {
        for (const auto* a : s.as) sig[a->spot] = cov_sigma(mkt, vs, a->x, m);
        if (C > 1 || lag) fill(m, q.last, last);
        std::fill(tail.begin(), tail.end(), T(0.0));
        double sum = 0.0;
        for (std::size_t j = n; j-- > 0;) {
            for (std::size_t ch = 0; m + 1 < q.end && ch < C; ++ch) out[q.at(ch, m, j)] = out[q.at(ch, m + 1, j)];
            const bool line = C > 1 && j == 0;  // o canal 2 de Asian e Ratio não depende de j
            if (q.day[j] <= nodes_[m] && !line) continue;
            fill(m, q.day[j], one);
            for (std::size_t f = 0; f < F; ++f) avg[f] = (one[f] * q.w[j] + tail[f] * 2.0) * (1.0 / (q.w[j] + 2.0 * sum));
            if (lag)
                for (std::size_t f = 0; f < F; ++f) gap[f] = last[f] - one[f];
            for (std::size_t ch = 0; ch < C; ++ch) {
                const bool fixed = s.form[ch][0][0] % 3 == 2;
                if (fixed && j > 0) continue;
                const int to = std::min(nodes_[m + 1], fixed ? q.last : q.day[j]) - nodes_[m];
                if (to <= 0) continue;
                T inc(0.0);
                for (const auto& pr : s.form[ch]) {
                    auto part = [&](std::size_t p) -> const std::vector<T>& { return p == kLagProfile ? gap : p % 3 == 0 ? one : p % 3 == 1 ? avg : last; };
                    const auto &u = part(pr[0]), &v = part(pr[1]);
                    for (std::size_t a = 0; a < F; ++a) {
                        const double ga = cov_sign(s, pr[0], a);
                        if (ga == 0.0) continue;
                        T r(0.0);
                        for (std::size_t b = 0; b < F; ++b) {
                            const double c = ga * cov_sign(s, pr[1], b) * s.cf.R[a * F + b];
                            if (c != 0.0 && !(spot[a] && spot[b])) r += (spot[b] ? sig[b] : v[b]) * c;
                        }
                        inc += (spot[a] ? sig[a] : u[a]) * r;
                    }
                }
                out[q.at(ch, m, j)] += inc * (cov_scale(s, ch) * to / double(kDaysPerYear));
            }
            for (std::size_t f = 0; f < F; ++f) tail[f] += one[f] * q.w[j];
            sum += q.w[j];
        }
    }
    return out;
}

// Reverso de rate_cov: adjunto de cada entrada da tabela -> vols das curvas e dos ativos
inline void GenericEngine::rate_cov_adjoint(const RateCov& q, const Vec* bar, std::vector<Vec>& bvol, std::vector<Vec>& bsig) const {
    const CovSetup s = cov_setup(mkt_, q);
    const std::size_t n = q.day.size(), F = s.cf.F, C = q.channels();
    std::map<std::size_t, std::vector<std::vector<double>>> S;
    std::map<std::size_t, std::vector<Vec>> bS;
    auto add = [&](std::size_t c) { if (!S.count(c)) S.emplace(c, cumulate(mkt_.curves[c].vol)), bS.emplace(c, std::vector<Vec>(mkt_.curves[c].vol.size() * Mact_, Vec{})); };
    add(s.cf.num);
    for (const auto* a : s.as) add(a->fgn);
    std::vector<char> spot(F, 0);
    for (const auto* a : s.as) spot[a->spot] = 1;
    const bool lag = q.kind == FlowKind::Scalar;
    std::vector<double> one(n * F), avg(n * F), last(F), sig(F), tail(F), den(n), gap(lag ? n * F : 0);
    std::vector<Vec> bg(lag ? n * F : 0);
    std::vector<Vec> cum(C * n, Vec{}), b1(n * F), b2(n * F), bl(F), bt(F);
    auto fill = [&](std::size_t m, int d, double* v) {
        std::fill(v, v + F, 0.0);
        cov_loads(mkt_, s, m, d, [&](std::size_t f, std::size_t c, std::size_t k, std::size_t gap, double th, double sign) {
            v[f] = sign * (S.at(c)[k][gap - 1] / 12.0 + (th > 0.0 ? th * mkt_.curves[c].vol[k][gap] : 0.0));
        });
    };
    auto back = [&](std::size_t m, int d, const Vec* v) {
        cov_loads(mkt_, s, m, d, [&](std::size_t f, std::size_t c, std::size_t k, std::size_t gap, double th, double sign) {
            axpy4(bS.at(c)[k * Mact_ + gap - 1], v[f], sign / 12.0);
            if (th > 0.0) axpy4(bvol[vol_begin_[c] + k * Mact_ + gap], v[f], sign * th);
        });
    };
    for (std::size_t m = 0; m < q.end; ++m) {
        for (std::size_t ch = 0; ch < C; ++ch)
            for (std::size_t j = 0; j < n; ++j) axpy4(cum[ch * n + j], bar[q.at(ch, m, j)], 1.0);
        for (const auto* a : s.as) sig[a->spot] = step_sigma(a->x, m);
        if (C > 1 || lag) fill(m, q.last, last.data());
        std::fill(tail.begin(), tail.end(), 0.0);
        double sum = 0.0;
        for (std::size_t j = n; j-- > 0;) {
            fill(m, q.day[j], &one[j * F]);
            den[j] = 1.0 / (q.w[j] + 2.0 * sum), sum += q.w[j];
            for (std::size_t f = 0; f < F; ++f) avg[j * F + f] = (one[j * F + f] * q.w[j] + 2.0 * tail[f]) * den[j], tail[f] += one[j * F + f] * q.w[j];
        }
        std::fill(bg.begin(), bg.end(), Vec{});
        for (std::size_t e = 0; e < gap.size(); ++e) gap[e] = last[e % F] - one[e];
        std::fill(b1.begin(), b1.end(), Vec{}), std::fill(b2.begin(), b2.end(), Vec{}), std::fill(bl.begin(), bl.end(), Vec{});
        for (std::size_t ch = 0; ch < C; ++ch) {
            const bool fixed = s.form[ch][0][0] % 3 == 2;
            for (std::size_t j = 0; j < (fixed ? 1 : n); ++j) {
                const int to = std::min(nodes_[m + 1], fixed ? q.last : q.day[j]) - nodes_[m];
                if (to <= 0) continue;
                const double e = cov_scale(s, ch) * to / double(kDaysPerYear);
                for (const auto& pr : s.form[ch])
                    for (int side = 0; side < 2; ++side) {  // R é simétrica: d/d um lado = R vezes o outro
                        const std::size_t p = pr[side], o = pr[1 - side];
                        const double* v = o == kLagProfile ? &gap[j * F] : o % 3 == 0 ? &one[j * F] : o % 3 == 1 ? &avg[j * F] : last.data();
                        Vec* to_bar = p == kLagProfile ? &bg[j * F] : p % 3 == 0 ? &b1[j * F] : p % 3 == 1 ? &b2[j * F] : bl.data();
                        for (std::size_t a = 0; a < F; ++a) {
                            const double ga = cov_sign(s, p, a);
                            if (ga == 0.0) continue;
                            double r = 0.0;
                            for (std::size_t b = 0; b < F; ++b)
                                if (!(spot[a] && spot[b])) r += cov_sign(s, o, b) * s.cf.R[a * F + b] * (spot[b] ? sig[b] : v[b]);
                            if (!spot[a]) { axpy4(to_bar[a], cum[ch * n + j], e * ga * r); continue; }
                            for (const auto* x : s.as)
                                if (x->spot == a) axpy4(bsig[sig_begin_[x->x] + seg_at_[x->x * nodes_.size() + m]], cum[ch * n + j], e * ga * r);
                        }
                    }
            }
        }
        for (std::size_t e = 0; e < bg.size(); ++e) axpy4(bl[e % F], bg[e], 1.0), axpy4(b1[e], bg[e], -1.0);
        std::fill(bt.begin(), bt.end(), Vec{});
        for (std::size_t j = 0; j < n; ++j) {  // bt: adjunto de `tail` somado sobre os fixings anteriores
            for (std::size_t f = 0; f < F; ++f) {
                axpy4(b1[j * F + f], b2[j * F + f], q.w[j] * den[j]), axpy4(b1[j * F + f], bt[f], q.w[j]);
                axpy4(bt[f], b2[j * F + f], 2.0 * den[j]);
            }
            back(m, q.day[j], &b1[j * F]);
        }
        if (C > 1 || lag) back(m, q.last, bl.data());
    }
    for (const auto& [c, b] : bS)
        for (std::size_t k = 0; k < mkt_.curves[c].vol.size(); ++k) {
            Vec v{};
            for (std::size_t d = Mact_; d-- > 1;) axpy4(v, b[k * Mact_ + d], 1.0), axpy4(bvol[vol_begin_[c] + k * Mact_ + d], v, 1.0);
        }
}

// Acha ou cria a tabela. Trades com os mesmos ativos, dias e pesos a dividem
inline std::uint32_t GenericEngine::cov_for(FlowKind kind, std::vector<std::uint32_t> assets, std::vector<int> day, std::vector<double> w, int last) {
    for (auto x : assets)
        if (!(kind == FlowKind::Scalar ? cfg_.fixing_lag : cfg_.option_rate_vol) || !mkt_.scalars[x].drift.rate_differential || mkt_.base_of(mkt_.curve(mkt_.scalars[x].drift.dom)) != mkt_.curve(mkt_.numeraire)) return kNone;
    const auto key = std::make_tuple(static_cast<int>(kind), assets, day, w, last);
    if (const auto it = cov_id_.find(key); it != cov_id_.end()) return it->second;
    const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_;
    RateCov q;
    q.kind = kind, q.assets = std::move(assets), q.day = std::move(day), q.w = std::move(w), q.last = last;
    q.end = static_cast<std::uint32_t>(std::lower_bound(nodes_.begin(), nodes_.end(), std::max(last, q.day.back())) - nodes_.begin());
    q.var = rate_cov(pm, q, vols_of(pm));
    q.begin = n_conv_, n_conv_ += q.var.size();
    if (kind == FlowKind::Asian)
        for (double v : q.var) q.boost.push_back(std::exp(v));
    if (kind == FlowKind::Scalar)
        for (double v : q.var) q.boost.push_back(std::exp(-v));
    covs_.push_back(std::move(q));
    return cov_id_[key] = static_cast<std::uint32_t>(covs_.size() - 1);
}

template <class Fixes>
std::uint32_t GenericEngine::cov_of(FlowKind kind, std::vector<std::uint32_t> assets, const Fixes& fix, int last) {
    std::vector<int> day;
    std::vector<double> w;
    for (const auto& k : fix) day.push_back(k.day), w.push_back(k.w);
    if (day.empty()) day.push_back(last), w.push_back(1.0);  // strike flutuante com a média toda fixada
    return cov_for(kind, std::move(assets), std::move(day), std::move(w), last);
}

// Atraso do fixing: um dia por fixing e, no strike flutuante, o do strike no fim. kNone se todos são pagos no próprio dia
template <class Fixes>
std::uint32_t GenericEngine::lag_of(std::uint32_t x, const Fixes& fix, std::optional<int> strike, int pay) {
    std::vector<int> day;
    for (const auto& k : fix) day.push_back(k.day);
    if (strike) day.push_back(*strike);
    if (day.empty() || day.front() >= pay) return kNone;
    std::vector<double> w(day.size(), 1.0);
    return cov_for(FlowKind::Scalar, {x}, std::move(day), std::move(w), pay);
}

template <class T>
T GenericEngine::lag_factor(const Work<T>& w, std::uint32_t id, std::size_t i, std::size_t j) const {
    if constexpr (std::is_same_v<T, aad::Number>)
        if (w.tv) return w.tv->cov[id][covs_[id].at(0, i, j)];  // já é e^{-c}
    return T(covs_[id].boost[covs_[id].at(0, i, j)]);
}

}  // namespace qf::xa::gmc
