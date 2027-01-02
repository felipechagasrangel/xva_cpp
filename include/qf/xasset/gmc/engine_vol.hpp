#pragma once
// Variâncias, drift e convexidade, cada uma com o seu reverso (vega).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

// ---- vol do ativo, por faixa ------------------------------------------------
// f(faixa, anos) para cada pedaço dos dias (d0, d1]
template <class F>
void GenericEngine::vol_pieces(std::size_t x, int d0, int d1, F&& f) const {
    const std::size_t n = mkt_.scalars[x].vol_steps();
    for (std::size_t b = 0; b < n && d0 < d1; ++b) {
        const int e = std::min(seg_end_[sig_begin_[x] + b], d1);
        if (e > d0) f(b, (e - d0) / double(kDaysPerYear)), d0 = e;
    }
}

inline double GenericEngine::variance(std::size_t x, int d0, int d1) const {
    if (wvar_[x].empty()) return sg_[sig_begin_[x]] * sg_[sig_begin_[x]] * ((d1 - d0) / double(kDaysPerYear));
    return wvar_[x][static_cast<std::size_t>(d1)] - wvar_[x][static_cast<std::size_t>(d0)];
}

// A mesma conta com a vol que apreça: só difere de variance() com GenericMarket::pricing
inline double GenericEngine::price_variance(std::size_t x, int d0, int d1) const {
    if (price_var_.empty()) return variance(x, d0, d1);
    const PriceVar& v = price_var_[x];
    return v.sum.empty() ? v.flat * ((d1 - d0) / double(kDaysPerYear)) : v.sum[static_cast<std::size_t>(d1)] - v.sum[static_cast<std::size_t>(d0)];
}

template <class T>
T GenericEngine::variance(const std::vector<T>& sigma, std::size_t x, int d0, int d1) const {
    T v(0.0);
    vol_pieces(x, d0, d1, [&](std::size_t b, double tau) { v += sigma[b] * sigma[b] * tau; });
    return v;
}

// O ajuste quanto usa a vol do câmbio, então o drift da curva estrangeira muda com a faixa dela
inline std::size_t GenericEngine::mu_steps(std::size_t c) const {
    const auto& cv = mkt_.curves[c];
    return cv.quanto_spot.empty() || cv.derived() || cv.drift == CurveDrift::Provided ? 1 : mkt_.scalars[mkt_.scalar(cv.quanto_spot)].vol_steps();
}

inline std::size_t GenericEngine::mu_offset(std::size_t c, std::size_t i) const {  // do passo i, dentro do drift da curva c
    return mu_steps(c) == 1 ? 0 : seg_at_[mkt_.scalar(mkt_.curves[c].quanto_spot) * nodes_.size() + i] * Mact_;
}

// Drift discreto da curva c, [faixa][tenor]. T = aad::Number na fita com vega.
template <class T>
std::vector<T> GenericEngine::drift_of(std::size_t c, const VolSet<T>& vs) const {
    const auto& cv = mkt_.curves[c];
    const auto& vol = vs.curve[c];
    const std::size_t K = cv.vol.size();
    const std::vector<double> R = own_correlation(c);
    const std::size_t B = mu_steps(c);
    std::vector<T> q(B * K, T(0.0)), S(K, T(0.0)), quanto(B);
    if (!cv.quanto_spot.empty()) {
        const std::size_t x = mkt_.scalar(cv.quanto_spot);
        for (std::size_t b = 0; b < B; ++b)
            for (std::size_t k = 0; k < K; ++k) q[b * K + k] = vs.sigma[x][b] * mkt_.corr.rho(cv.factor_name(k), cv.quanto_spot);
    }
    std::vector<T> mu(B * Mact_, T(0.0));
    T prev(0.0);
    // curva de hazard: |S_juros + S_hazard|^2 - |S_juros|^2 = |S_hazard|^2 + 2 S_juros . S_hazard
    // projeção: h vol(d) . ( S_desconto(d-1) + vol_desconto(d) / 2 ). Com as duas curvas iguais, é o drift de uma curva só
    const std::size_t r = mkt_.drift_partner(c), Kr = r == c ? 0 : mkt_.curves[r].vol.size();
    std::vector<T> Sr(Kr, T(0.0));
    const bool projection = !cv.discounted_by.empty();
    for (std::size_t d = 1; d < Mact_; ++d) {
        T quad(0.0);
        std::fill(quanto.begin(), quanto.end(), T(0.0));
        for (std::size_t k = 0; k < K; ++k) {
            S[k] += vol[k][d];
            for (std::size_t b = 0; b < B; ++b) quanto[b] += q[b * K + k] * vol[k][d];
        }
        if (projection) {
            T cross(0.0);
            for (std::size_t a = 0; a < Kr; ++a) {
                const T mid = Sr[a] + 0.5 * vs.curve[r][a][d];
                Sr[a] += vs.curve[r][a][d];
                for (std::size_t b = 0; b < K; ++b) cross += mid * mkt_.corr.rho(mkt_.curves[r].factor_name(a), cv.factor_name(b)) * vol[b][d];
            }
            for (std::size_t b = 0; b < B; ++b) mu[b * Mact_ + d] = cv.h * cross - quanto[b];
            continue;
        }
        for (std::size_t a = 0; a < K; ++a)
            for (std::size_t b = 0; b < K; ++b) quad += S[a] * R[a * K + b] * S[b];
        for (std::size_t a = 0; a < Kr; ++a) {
            Sr[a] += vs.curve[r][a][d];
            for (std::size_t b = 0; b < K; ++b) quad += Sr[a] * (2.0 * mkt_.corr.rho(mkt_.curves[r].factor_name(a), cv.factor_name(b))) * S[b];
        }
        for (std::size_t b = 0; b < B; ++b) mu[b * Mact_ + d] = 0.5 * cv.h * (quad - prev) - quanto[b];
        prev = quad;
    }
    return mu;
}

// Reverso de drift_of: adjuntos de mu -> vols da curva e vol do câmbio do quanto
inline void GenericEngine::drift_adjoint(std::size_t c, const Vec* bmu, std::vector<Vec>& bvol, std::vector<Vec>& bsig) const {
    const auto& cv = mkt_.curves[c];
    if (cv.drift == CurveDrift::Provided) return;
    const std::size_t K = cv.vol.size();
    const std::vector<double> R = own_correlation(c);
    const bool quanto = !cv.quanto_spot.empty();
    const std::size_t x = quanto ? mkt_.scalar(cv.quanto_spot) : 0;
    std::vector<double> S(K * Mact_, 0.0);
    for (std::size_t k = 0; k < K; ++k)
        for (std::size_t d = 1; d < Mact_; ++d) S[k * Mact_ + d] = S[k * Mact_ + d - 1] + cv.vol[k][d];
    std::vector<Vec> bS(K, Vec{});  // soma dos adjuntos de S_e, e >= d
    const std::size_t r = mkt_.drift_partner(c), Kr = r == c ? 0 : mkt_.curves[r].vol.size();
    std::vector<double> Sr(Kr * Mact_, 0.0), Rr(Kr * K);
    std::vector<Vec> bSr(Kr, Vec{});
    for (std::size_t a = 0; a < Kr; ++a) {
        for (std::size_t d = 1; d < Mact_; ++d) Sr[a * Mact_ + d] = Sr[a * Mact_ + d - 1] + mkt_.curves[r].vol[a][d];
        for (std::size_t b = 0; b < K; ++b) Rr[a * K + b] = mkt_.corr.rho(mkt_.curves[r].factor_name(a), cv.factor_name(b));
    }
    const std::size_t B = mu_steps(c);
    const bool projection = !cv.discounted_by.empty();
    std::vector<Vec> all(bmu, bmu + Mact_);  // a parte sem quanto é a mesma em todas as faixas
    for (std::size_t b = 1; b < B; ++b)
        for (std::size_t d = 1; d < Mact_; ++d) axpy4(all[d], bmu[b * Mact_ + d], 1.0);
    for (std::size_t d = Mact_; d-- > 1;) {
        Vec bq = all[d];
        if (projection) {
            for (std::size_t a = 0; a < Kr; ++a) {  // bSr: adjuntos de S_desconto(e - 1), e > d
                double g = 0.0;
                for (std::size_t b = 0; b < K; ++b) g += Rr[a * K + b] * cv.vol[b][d];
                Vec& out = bvol[vol_begin_[r] + a * Mact_ + d];
                axpy4(out, bSr[a], 1.0);
                axpy4(out, bq, 0.5 * cv.h * g);
                axpy4(bSr[a], bq, cv.h * g);
            }
        } else if (d + 1 < Mact_) {
            axpy4(bq, all[d + 1], -1.0);
        }
        for (std::size_t a = 0; !projection && a < Kr; ++a) {
            double RS = 0.0;
            for (std::size_t b = 0; b < K; ++b) RS += Rr[a * K + b] * S[b * Mact_ + d];
            axpy4(bSr[a], bq, cv.h * RS);
            axpy4(bvol[vol_begin_[r] + a * Mact_ + d], bSr[a], 1.0);
        }
        for (std::size_t k = 0; k < K; ++k) {
            Vec& out = bvol[vol_begin_[c] + k * Mact_ + d];
            if (projection) {
                double mid = 0.0;
                for (std::size_t a = 0; a < Kr; ++a) mid += Rr[a * K + k] * (Sr[a * Mact_ + d] - 0.5 * mkt_.curves[r].vol[a][d]);
                axpy4(out, bq, cv.h * mid);
            } else {
                double RS = 0.0;
                for (std::size_t b = 0; b < K; ++b) RS += R[k * K + b] * S[b * Mact_ + d];
                for (std::size_t a = 0; a < Kr; ++a) RS += Rr[a * K + k] * Sr[a * Mact_ + d];
                axpy4(bS[k], bq, 0.5 * cv.h * 2.0 * RS);
                axpy4(out, bS[k], 1.0);
            }
            if (quanto) {
                const double rho = mkt_.corr.rho(cv.factor_name(k), cv.quanto_spot);
                for (std::size_t b = 0; b < B; ++b) {
                    axpy4(out, bmu[b * Mact_ + d], -sg_[sig_begin_[x] + b] * rho);
                    axpy4(bsig[sig_begin_[x] + b], bmu[b * Mact_ + d], -cv.vol[k][d] * rho);
                }
            }
        }
    }
}

// Term SOFR, ou intramonth = false: um ponto por passo, como na simulação (a taxa do mês corrente não anda).
// CDI e SOFR 1D: a integral em tempo contínuo. O tenor de d meses usa vol[d], do meio de um mês ao meio do outro, e abaixo
// de 1 mês e meio vale vol[1]. A carga é linear por partes, então Simpson é exato em cada trecho
inline auto GenericEngine::rate_points(const Caplet& q) const -> std::vector<RatePoint> {
    std::vector<RatePoint> out;
    const std::array<int, 2> edge{nodes_[q.pay], nodes_[q.start]};
    if (!q.continuous) {
        for (std::size_t m = 0; m < q.end; ++m) {
            RatePoint p{m, (nodes_[m + 1] - nodes_[m]) / double(kDaysPerYear), {}};
            for (int j = 0; j < 2; ++j) {
                const int gap = edge[j] / kDaysPerBucket - nodes_[m] / kDaysPerBucket;
                if (gap > 0) p.side[j] = {gap, (edge[j] % kDaysPerBucket) / double(kDaysPerYear), 0.0};
            }
            out.push_back(p);
        }
        return out;
    }
    // o último tenor sai do prazo do trade, e não do da carteira: o preço não pode depender dos vizinhos
    const int rows = static_cast<int>(mkt_.curves[q.c].vol.at(0).size());
    const int top = std::min(std::max(1, (edge[0] + kDaysPerBucket - 1) / kDaysPerBucket - 1), rows - 1);
    auto load = [&](double days) -> Load {
        if (days <= 0.0) return {};
        if (top < 1) return {0, days / kDaysPerYear, 0.0};
        const int d = std::clamp(static_cast<int>(std::floor(days / kDaysPerBucket + 0.5)), 1, top);
        return {d, (days - (d - 0.5) * kDaysPerBucket) / kDaysPerYear, 0.5 / 12.0};
    };
    for (std::size_t m = 0; m < q.end; ++m) {
        const double lo = nodes_[m], hi = nodes_[m + 1];
        std::vector<double> cut{lo, hi};
        for (int x : edge) {
            if (x > lo && x < hi) cut.push_back(x);
            for (double u = x - 1.5 * kDaysPerBucket - kDaysPerBucket * std::floor((x - 1.5 * kDaysPerBucket - lo) / kDaysPerBucket); u <= x - 1.5 * kDaysPerBucket && u < hi; u += kDaysPerBucket)
                if (u > lo) cut.push_back(u);
        }
        std::sort(cut.begin(), cut.end());
        for (std::size_t c = 0; c + 1 < cut.size(); ++c) {
            const double a = cut[c], b = cut[c + 1];
            if (b - a < 1e-9) continue;
            for (int k = 0; k < 3; ++k) {
                const double u = a + 0.5 * k * (b - a);
                out.push_back({m, (k == 1 ? 4.0 : 1.0) * (b - a) / (6.0 * kDaysPerYear), {load(edge[0] - u), load(edge[1] - u)}});
            }
        }
    }
    return out;
}

// Por nó: variância de ln R = int_S^E f até a taxa ficar conhecida
template <class T>
std::vector<T> GenericEngine::rate_variance(const GenericMarket& mkt, const Caplet& q, const std::vector<std::vector<T>>& vol) const {
    std::vector<T> v(nodes_.size(), T(0.0));
    const auto& cv = mkt.curves[q.c];
    const std::size_t K = cv.vol.size();
    std::vector<std::string> names;
    for (std::size_t k = 0; k < K; ++k) names.push_back(cv.factor_name(k));
    const auto R = mkt.corr.submatrix(names);
    const auto S = cumulate(vol);
    std::vector<T> a(K);
    const auto points = rate_points(q);
    std::size_t n = points.size();
    for (std::size_t m = q.end; m-- > 0;) {
        v[m] = v[m + 1];
        for (; n > 0 && points[n - 1].m == m; --n) {
            const RatePoint& p = points[n - 1];
            for (std::size_t k = 0; k < K; ++k) {
                a[k] = T(0.0);
                for (int j = 0; j < 2; ++j) {
                    const Load& l = p.side[j];
                    const double sign = j ? -1.0 : 1.0;
                    if (l.gap > 0) a[k] += sign / 12.0 * S[k][static_cast<std::size_t>(l.gap - 1)];
                    if (l.theta != 0.0) a[k] += sign * l.theta * vol[k][static_cast<std::size_t>(l.gap)];
                    if (l.first != 0.0) a[k] += sign * l.first * vol[k][1];
                }
            }
            T quad(0.0);
            for (std::size_t i = 0; i < K; ++i)
                for (std::size_t j = 0; j < K; ++j) quad += a[i] * R[i * K + j] * a[j];
            v[m] += quad * p.w;
        }
    }
    return v;
}

// Reverso: adjunto da variância de cada nó -> vols da curva
inline void GenericEngine::rate_variance_adjoint(const Caplet& q, const Vec* bv, std::vector<Vec>& bvol) const {
    if (Mact_ < 2) return;  // carteira toda dentro do 1o mês: o motor não tem vega de tenor nenhum
    const auto& vol = mkt_.curves[q.c].vol;
    const std::size_t K = vol.size();
    const auto R = own_correlation(q.c);
    const auto S = cumulate(vol);
    std::vector<Vec> bS(K * Mact_, Vec{});
    std::vector<double> a(K);
    Vec cum{};  // a variância do nó i soma os passos m >= i
    std::size_t next = 0;
    for (const RatePoint& p : rate_points(q)) {
        for (; next <= p.m; ++next) axpy4(cum, bv[next], 1.0);
        for (std::size_t k = 0; k < K; ++k) {
            a[k] = 0.0;
            for (int j = 0; j < 2; ++j) {
                const Load& l = p.side[j];
                const double x = (l.gap > 0 ? S[k][static_cast<std::size_t>(l.gap - 1)] / 12.0 : 0.0) + (l.theta != 0.0 ? l.theta * vol[k][static_cast<std::size_t>(l.gap)] : 0.0) + (l.first != 0.0 ? l.first * vol[k][1] : 0.0);
                a[k] += j ? -x : x;
            }
        }
        for (std::size_t k = 0; k < K; ++k) {
            double g = 0.0;
            for (std::size_t j = 0; j < K; ++j) g += 2.0 * p.w * R[k * K + j] * a[j];
            for (int j = 0; j < 2; ++j) {
                const Load& l = p.side[j];
                const double s = j ? -g : g;
                const std::size_t at = vol_begin_[q.c] + k * Mact_;
                if (l.gap > 0) axpy4(bS[k * Mact_ + static_cast<std::size_t>(l.gap - 1)], cum, s / 12.0);
                if (l.theta != 0.0) axpy4(bvol[at + static_cast<std::size_t>(l.gap)], cum, s * l.theta);
                if (l.first != 0.0) axpy4(bvol[at + 1], cum, s * l.first);
            }
        }
    }
    for (std::size_t k = 0; k < K; ++k) {
        Vec s{};
        for (std::size_t d = Mact_; d-- > 1;) axpy4(s, bS[k * Mact_ + d], 1.0), axpy4(bvol[vol_begin_[q.c] + k * Mact_ + d], s, 1.0);
    }
}

inline auto GenericEngine::convexity_factors(const GenericMarket& mkt, const std::vector<LogTerm>& terms) const -> ConvexityFactors {
    ConvexityFactors o;
    o.num = mkt.curve(mkt.numeraire);
    std::vector<std::string> names;
    for (std::size_t k = 0; k < mkt.curves[o.num].vol.size(); ++k) names.push_back(mkt.curves[o.num].factor_name(k));
    for (const auto& t : terms) {
        if (!t.index || std::any_of(o.assets.begin(), o.assets.end(), [&](const auto& a) { return a.x == t.x; })) continue;
        ConvexityFactors::Asset a;
        a.x = t.x, a.fgn = mkt.base_of(mkt.curve(mkt.scalars[t.x].drift.foreign)), a.off = names.size();
        for (std::size_t k = 0; k < mkt.curves[a.fgn].vol.size(); ++k) names.push_back(mkt.curves[a.fgn].factor_name(k));
        a.spot = names.size();
        names.push_back(mkt.scalars[t.x].name);
        o.assets.push_back(a);
    }
    o.F = names.size();
    o.R.resize(o.F * o.F);  // por nome: a curva estrangeira pode ser a própria doméstica
    for (std::size_t a = 0; a < o.F; ++a)
        for (std::size_t b = 0; b < o.F; ++b)
            o.R[a * o.F + b] = names[a] == names[b] ? 1.0 : mkt.corr.rho(names[a], names[b]);
    return o;
}

template <class T>
std::vector<std::vector<T>> GenericEngine::cumulate(std::vector<std::vector<T>> S) {
    for (auto& row : S) {
        row[0] = T(0.0);
        for (std::size_t d = 1; d < row.size(); ++d) row[d] += row[d - 1];
    }
    return S;
}

template <class T>
std::vector<T> GenericEngine::log_convexity(const GenericMarket& mkt, const std::vector<LogTerm>& terms, const VolSet<T>& vs) const {
    std::vector<T> K(nodes_.size(), T(0.0));
    const ConvexityFactors cf = convexity_factors(mkt, terms);
    const std::size_t F = cf.F;
    const auto Sn = cumulate(vs.curve[cf.num]);
    std::vector<std::vector<std::vector<T>>> Sf;
    for (const auto& a : cf.assets) Sf.push_back(cumulate(vs.curve[a.fgn]));
    auto quad = [&](const std::vector<T>& v) {
        T q(0.0);
        for (std::size_t a = 0; a < F; ++a)
            for (std::size_t b = 0; b < F; ++b) q += v[a] * cf.R[a * F + b] * v[b];
        return q;
    };
    std::vector<T> one(F), all(F);
    for (std::size_t m = nodes_.size() - 1; m-- > 0;) {
        const double dt = (nodes_[m + 1] - nodes_[m]) / double(kDaysPerYear);
        const int bm = nodes_[m] / kDaysPerBucket;
        std::fill(all.begin(), all.end(), T(0.0));
        T sum(0.0);
        bool live = false;
        for (const auto& t : terms) {
            if (m >= t.node) continue;  // já conhecido
            live = true;
            std::fill(one.begin(), one.end(), T(0.0));
            const int gap = nodes_[t.node] / kDaysPerBucket - bm;
            const double th = (nodes_[t.node] % kDaysPerBucket) / double(kDaysPerYear);
            const auto* as = cf.of(t);
            const auto& vol = vs.curve[as ? as->fgn : cf.num];
            const auto& S = as ? Sf[static_cast<std::size_t>(as - cf.assets.data())] : Sn;
            for (std::size_t k = 0; k < vol.size() && gap > 0; ++k) {
                T load = S[k][static_cast<std::size_t>(gap - 1)] / 12.0;
                if (th > 0.0) load += th * vol[k][static_cast<std::size_t>(gap)];
                one[(as ? as->off : 0) + k] = -load;
            }
            if (as) one[as->spot] = vs.sigma[t.x][&mkt == &mkt_ ? seg_at_[t.x * nodes_.size() + m] : mkt.scalars[t.x].vol_steps() == 1 ? 0 : mkt.scalars[t.x].vol_shape.bucket(node_time(m))];
            sum += t.c * quad(one);
            for (std::size_t a = 0; a < F; ++a) all[a] += t.c * one[a];
        }
        K[m] = K[m + 1];
        if (live) K[m] += 0.5 * dt * (quad(all) - sum);
    }
    return K;
}

// Reverso de log_convexity: bK por nó -> vols das curvas e do ativo
inline void GenericEngine::convexity_adjoint(const LogFlow& l, const Vec* bK, std::vector<Vec>& bvol, std::vector<Vec>& bsig) const {
    const ConvexityFactors cf = convexity_factors(mkt_, l.terms);
    const std::size_t F = cf.F;
    const auto Sn = cumulate(mkt_.curves[cf.num].vol);
    std::vector<std::vector<std::vector<double>>> Sf;
    for (const auto& a : cf.assets) Sf.push_back(cumulate(mkt_.curves[a.fgn].vol));
    std::vector<double> one(l.terms.size() * F), all(F), Ra(F);
    std::vector<Vec> bS(F * Mact_, Vec{});  // adjunto da soma acumulada de cada fator
    auto times_R = [&](const double* v, std::size_t a) {
        double s = 0.0;
        for (std::size_t b = 0; b < F; ++b) s += cf.R[a * F + b] * v[b];
        return s;
    };
    Vec cum{};  // K(t_i) soma os passos m >= i
    for (std::size_t m = 0; m < l.nodes; ++m) {
        axpy4(cum, bK[m], 1.0);
        const double dt = (nodes_[m + 1] - nodes_[m]) / double(kDaysPerYear);
        const int bm = nodes_[m] / kDaysPerBucket;
        for (int pass = 0; pass < 2; ++pass) {
            if (pass == 0) std::fill(all.begin(), all.end(), 0.0);
            if (pass == 1)
                for (std::size_t a = 0; a < F; ++a) Ra[a] = times_R(all.data(), a);
            for (std::size_t j = 0; j < l.terms.size(); ++j) {
                const LogTerm& t = l.terms[j];
                if (m >= t.node) continue;
                double* o = &one[j * F];
                const auto* as = cf.of(t);
                const std::size_t off = as ? as->off : 0, c = as ? as->fgn : cf.num, x = t.x;
                const int gap = nodes_[t.node] / kDaysPerBucket - bm;
                const double th = (nodes_[t.node] % kDaysPerBucket) / double(kDaysPerYear);
                const std::size_t KK = mkt_.curves[c].vol.size();
                if (pass == 0) {
                    std::fill(o, o + F, 0.0);
                    for (std::size_t k = 0; k < KK && gap > 0; ++k)
                        o[off + k] = -((as ? Sf[static_cast<std::size_t>(as - cf.assets.data())] : Sn)[k][static_cast<std::size_t>(gap - 1)] / 12.0 +
                                       (th > 0.0 ? th * mkt_.curves[c].vol[k][static_cast<std::size_t>(gap)] : 0.0));
                    if (as) o[as->spot] = step_sigma(x, m);
                    for (std::size_t a = 0; a < F; ++a) all[a] += t.c * o[a];
                    continue;
                }
                // d/d one = dt c ( R all - R one )
                for (std::size_t k = 0; k < KK && gap > 0; ++k) {
                    const double g = -dt * t.c * (Ra[off + k] - times_R(o, off + k));
                    axpy4(bS[(off + k) * Mact_ + static_cast<std::size_t>(gap - 1)], cum, g / 12.0);
                    if (th > 0.0) axpy4(bvol[vol_begin_[c] + k * Mact_ + static_cast<std::size_t>(gap)], cum, g * th);
                }
                if (as) axpy4(bsig[sig_begin_[x] + seg_at_[x * nodes_.size() + m]], cum, dt * t.c * (Ra[as->spot] - times_R(o, as->spot)));
            }
        }
    }
    auto spread = [&](std::size_t c, std::size_t off) {
        for (std::size_t k = 0; k < mkt_.curves[c].vol.size(); ++k) {
            Vec s{};
            for (std::size_t d = Mact_; d-- > 1;) {
                axpy4(s, bS[(off + k) * Mact_ + d], 1.0);
                axpy4(bvol[vol_begin_[c] + k * Mact_ + d], s, 1.0);
            }
        }
    };
    spread(cf.num, 0);
    for (const auto& a : cf.assets) spread(a.fgn, a.off);
}

// Por passo: quanto cada fator mexe em ln F(t, nó `end`): + carga da curva doméstica, - a da estrangeira, + sigma do ativo
template <class T>
std::vector<T> GenericEngine::forward_variance(const GenericMarket& mkt, std::uint32_t x, std::uint32_t end, const VolSet<T>& vs) const {
    const ConvexityFactors cf = convexity_factors(mkt, {LogTerm{1.0, end, true, kNone, x}});
    const auto& as = cf.assets.front();
    const auto Sd = cumulate(vs.curve[cf.num]), Sf = cumulate(vs.curve[as.fgn]);
    std::vector<T> v(nodes_.size(), T(0.0)), a(cf.F);
    for (std::size_t m = end; m-- > 0;) {
        const int gap = nodes_[end] / kDaysPerBucket - nodes_[m] / kDaysPerBucket;
        const double th = (nodes_[end] % kDaysPerBucket) / double(kDaysPerYear);
        auto load = [&](const auto& S, const auto& vol, std::size_t k) {
            T l(0.0);
            if (gap > 0) l += S[k][static_cast<std::size_t>(gap - 1)] / 12.0;
            if (gap > 0 && th > 0.0) l += th * vol[k][static_cast<std::size_t>(gap)];
            return l;
        };
        for (std::size_t k = 0; k < Sd.size(); ++k) a[k] = load(Sd, vs.curve[cf.num], k);
        for (std::size_t k = 0; k < Sf.size(); ++k) a[as.off + k] = -load(Sf, vs.curve[as.fgn], k);
        a[as.spot] = vs.sigma[x][&mkt == &mkt_ ? seg_at_[x * nodes_.size() + m] : mkt.scalars[x].vol_steps() == 1 ? 0 : mkt.scalars[x].vol_shape.bucket(node_time(m))];
        T quad(0.0);
        for (std::size_t i = 0; i < cf.F; ++i)
            for (std::size_t j = 0; j < cf.F; ++j) quad += a[i] * cf.R[i * cf.F + j] * a[j];
        v[m] = v[m + 1] + quad * ((nodes_[m + 1] - nodes_[m]) / double(kDaysPerYear));
    }
    return v;
}

// Reverso: adjunto da variância de cada nó -> vols das duas curvas e do ativo
inline void GenericEngine::forward_variance_adjoint(const ForwardVar& q, const Vec* bv, std::vector<Vec>& bvol, std::vector<Vec>& bsig) const {
    const ConvexityFactors cf = convexity_factors(mkt_, {LogTerm{1.0, q.end, true, kNone, q.x}});
    const auto& as = cf.assets.front();
    const std::array<std::size_t, 2> curve{cf.num, as.fgn}, off{0, as.off};
    const std::array<std::vector<std::vector<double>>, 2> S{cumulate(mkt_.curves[cf.num].vol), cumulate(mkt_.curves[as.fgn].vol)};
    std::vector<Vec> bS(cf.F * Mact_, Vec{});
    std::vector<double> a(cf.F);
    Vec cum{};
    for (std::size_t m = 0; m < q.end; ++m) {
        axpy4(cum, bv[m], 1.0);
        const double dt = (nodes_[m + 1] - nodes_[m]) / double(kDaysPerYear), th = (nodes_[q.end] % kDaysPerBucket) / double(kDaysPerYear);
        const int gap = nodes_[q.end] / kDaysPerBucket - nodes_[m] / kDaysPerBucket;
        for (int c = 0; c < 2; ++c)
            for (std::size_t k = 0; k < S[c].size(); ++k)
                a[off[c] + k] = gap <= 0 ? 0.0 : (c ? -1.0 : 1.0) * (S[c][k][static_cast<std::size_t>(gap - 1)] / 12.0 + (th > 0.0 ? th * mkt_.curves[curve[c]].vol[k][static_cast<std::size_t>(gap)] : 0.0));
        a[as.spot] = step_sigma(q.x, m);
        auto grad = [&](std::size_t i) {
            double g = 0.0;
            for (std::size_t j = 0; j < cf.F; ++j) g += 2.0 * dt * cf.R[i * cf.F + j] * a[j];
            return g;
        };
        for (int c = 0; c < 2 && gap > 0; ++c)
            for (std::size_t k = 0; k < S[c].size(); ++k) {
                const double g = (c ? -1.0 : 1.0) * grad(off[c] + k);
                axpy4(bS[(off[c] + k) * Mact_ + static_cast<std::size_t>(gap - 1)], cum, g / 12.0);
                if (th > 0.0) axpy4(bvol[vol_begin_[curve[c]] + k * Mact_ + static_cast<std::size_t>(gap)], cum, g * th);
            }
        axpy4(bsig[sig_begin_[q.x] + seg_at_[q.x * nodes_.size() + m]], cum, grad(as.spot));
    }
    for (int c = 0; c < 2; ++c)
        for (std::size_t k = 0; k < S[c].size(); ++k) {
            Vec s{};
            for (std::size_t d = Mact_; d-- > 1;) axpy4(s, bS[(off[c] + k) * Mact_ + d], 1.0), axpy4(bvol[vol_begin_[curve[c]] + k * Mact_ + d], s, 1.0);
        }
}

}  // namespace qf::xa::gmc
