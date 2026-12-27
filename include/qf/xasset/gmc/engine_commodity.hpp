#pragma once
// Razão de dois ativos e PTAX diária: compilação, preço e reverso.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "qf/xasset/netting.hpp"
#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

template <class Want, class SlotOf>
void GenericEngine::compile_daily(const GenericFlow& f, const std::string& id, Flow& o, Want&& want, SlotOf&& slot, bool store) {
    auto bad = [&](const char* m) { return std::invalid_argument("Trade " + id + ": media com a PTAX de cada dia " + m); };
    if (!f.option || f.scalar.empty() || f.average.empty() || f.t_fix || f.fixing || f.t_reset || f.reset_fixing || f.floating_strike) throw bad("so em opcao sobre a media");
    if (!(f.strike > 0.0)) throw bad("pede strike > 0");
    DailyFlow d;
    d.vs = o.vs, d.x = static_cast<std::uint32_t>(mkt_.scalar(f.scalar)), d.y = static_cast<std::uint32_t>(mkt_.scalar(f.per));
    const auto &sx = mkt_.scalars[d.x], &sy = mkt_.scalars[d.y];
    if (sx.jumps_with != sy.name || !sx.drift.rate_differential || !sy.drift.rate_differential || dom_[d.x] != num_ || dom_[d.y] != num_)
        throw bad("pede os dois ativos em RateDifferential contra o numerario, e o primeiro saltando com o segundo");
    const int pay = to_day(f.t_pay, id);
    int before = std::numeric_limits<int>::min();
    for (const auto& q : f.average) {
        const int day = to_day(q.t, id);
        if (day <= before || day > pay || !(q.weight > 0.0)) throw bad("com fixing fora de ordem, depois do pagamento ou com peso <= 0");
        before = day;
        if (q.value.has_value() != (day <= 0) || q.per_value.has_value() != (day <= 0)) throw bad(day <= 0 ? "com fixing passado sem preco ou sem PTAX" : "com valor para um dia futuro");
        if (day <= 0) {
            d.known += q.weight * (*q.value - f.strike) * *q.per_value;
            continue;
        }
        d.u.fix.push_back(locate_fixing(d.u, sx, day, q.weight, want, slot));
        d.v.fix.push_back(locate_fixing(d.v, sy, day, q.weight * f.strike, want, slot));
    }
    const double sign = f.call ? 1.0 : -1.0;
    if (d.u.fix.empty()) {  // tudo fixado: fluxo fixo
        o.a *= std::max(sign * d.known, 0.0);
        return;
    }
    o.kind = FlowKind::Daily, o.option = true, o.w = sign, o.fx = true, o.rfx = RatioFx::Daily, o.x = d.x;
    if (!store) return;
    const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_;
    o.ratio = static_cast<std::uint32_t>(dailies_.size());
    o.lag = lag_of(d.x, d.u.fix, std::nullopt, pay), o.lag_y = lag_of(d.y, d.v.fix, std::nullopt, pay);
    o.cov = d.cov = cov_of(FlowKind::Daily, {d.x, d.y}, d.u.fix, d.u.fix.back().day);
    daily_var_.push_back(daily_var<double>(d, pm, vols_of(pm).sigma, vols_of(mkt_).sigma, d.cov == kNone ? nullptr : &covs_[d.cov].var));
    const auto& v = daily_var_.back();
    auto fixed = [](const std::vector<double>& a) { return std::vector<aad::Number>(a.begin(), a.end()); };
    daily_const_.push_back({fixed(v.gu), fixed(v.gv), fixed(v.guv), fixed(v.bu), fixed(v.bv)});
    dailies_.push_back(std::move(d));
}

template <class T>
auto GenericEngine::daily_var(const DailyFlow& d, const GenericMarket& m, const std::vector<std::vector<T>>& sigma, const std::vector<std::vector<T>>& simulated, const std::vector<T>* rates) const -> DailyVar<T> {
    DailyVar<T> o;
    const std::size_t n = d.u.fix.size();
    const double rho = m.corr.rho(m.scalars[d.x].name, m.scalars[d.y].name);
    o.gu.assign(nodes_.size() * n, T(0.0)), o.gv = o.gu, o.guv = o.gu, o.bu.assign(n, T(0.0)), o.bv = o.bu;
    const auto &sx = sigma[d.x], &sy = sigma[d.y];
    for (std::size_t i = 0; i < nodes_.size() && nodes_[i] < d.u.fix.back().day; ++i) {
        T uu(0.0), vv(0.0), uv(0.0);
        int from = nodes_[i];
        for (std::size_t j = 0; j < n; ++j) {
            const int day = d.u.fix[j].day;
            if (day <= from) continue;
            joint_pieces(m, d.x, d.y, from, day, [&](std::size_t a, std::size_t b, double tau) {
                uu += sx[a] * sx[a] * tau, vv += sy[b] * sy[b] * tau, uv += sx[a] * sy[b] * (rho * tau);
            });
            from = day;
            auto put = [&](std::vector<T>& g, const T& v, std::size_t ch) { g[i * n + j] = minus_one(rates ? T((v + (*rates)[covs_[d.cov].at(ch, i, j)]) * d.vs) : T(v * d.vs)); };
            put(o.gu, uu, 0), put(o.gv, vv, 1), put(o.guv, uv, 2);
        }
    }
    for (std::size_t j = 0; j < n; ++j) {
        const auto& q = d.u.fix[j];
        if (q.a == q.b) continue;
        const T &a = simulated[d.x][seg_at_[d.x * nodes_.size() + q.a]], &b = simulated[d.y][seg_at_[d.y * nodes_.size() + q.a]];
        o.bu[j] = a * a * q.var, o.bv[j] = b * b * q.var;
    }
    return o;
}

// Fluxo sobre a razão de dois ativos. Devolve a data do último fixing
template <class AddLog>
double GenericEngine::compile_ratio(const GenericFlow& f, const std::string& id, Flow& o, AddLog&& add_log, bool store) {
    auto bad = [&](const char* m) { return std::invalid_argument("Trade " + id + ": razao " + m); };
    if (f.scalar.empty() || f.t_reset || f.reset_fixing || f.floating_strike || (!f.average.empty() && (f.t_fix || f.fixing))) throw bad("so com t_fix ou media, sem reset nem strike flutuante");
    const std::size_t x = mkt_.scalar(f.scalar), y = ratio_per(f);
    const auto &sx = mkt_.scalars[x], &sy = mkt_.scalars[y];
    if (sx.jumps_with != sy.name || !sx.drift.rate_differential || !sy.drift.rate_differential || dom_[x] != num_ || dom_[y] != num_)
        throw bad("pede os dois ativos em RateDifferential contra o numerario, e o primeiro saltando com o segundo");
    if (f.option && !(f.strike > 0.0)) throw bad("com opcao pede strike > 0");
    std::vector<AverageFixing> pts = f.average;
    if (pts.empty()) pts.push_back({f.t_fix.value_or(f.t_pay), 1.0, f.fixing});
    RatioFlow r;
    r.x = static_cast<std::uint32_t>(x), r.y = static_cast<std::uint32_t>(y), r.vs = o.vs;
    const int pay = to_day(f.t_pay, id), end = to_day(pts.back().t, id);
    int before = std::numeric_limits<int>::min();
    const double sign = f.call ? 1.0 : -1.0;
    for (const auto& q : pts) {
        const int d = to_day(q.t, id);
        if (d <= before || d > pay || !(q.weight > 0.0)) throw bad("com fixing fora de ordem, depois do pagamento ou com peso <= 0");
        before = d;
        if (q.value.has_value() != (d <= 0)) {
            if (d <= 0) throw bad("com fixing passado sem valor");
            throw bad("com valor para um dia futuro");
        }
        if (d <= 0) {
            r.known += q.weight * *q.value;
            continue;
        }
        RatioFlow::Fix k;
        k.day = d, k.w = q.weight;
        const auto it = std::lower_bound(nodes_.begin(), nodes_.end(), d);
        k.b = static_cast<std::uint32_t>(it - nodes_.begin()), k.a = *it == d ? k.b : k.b - 1;
        if (k.a != k.b) k.u = double(d - nodes_[k.a]) / (nodes_[k.b] - nodes_[k.a]);
        const int m0 = (d - 1) / kDaysPerBucket * kDaysPerBucket;
        const std::uint32_t left = node_of_day_[m0];
        if (r.spans.empty() || r.spans.back().left != left) r.spans.push_back({left, node_of_day_[std::min(m0 + kDaysPerBucket, end)], kNone, kNone});
        k.span = static_cast<std::uint32_t>(r.spans.size() - 1);
        r.fix.push_back(k);
    }
    if (end <= 0) {  // tudo fixado: fluxo fixo
        if (f.ratio_fx != RatioFx::Fixed && !f.per_fixing) throw bad("com o cambio final passado sem valor");
        const double X = f.ratio_fx == RatioFx::Fixed ? 1.0 : *f.per_fixing;
        auto pay_off = [&](double v) { return f.option ? std::max(sign * (v - f.strike), 0.0) : v; };
        o.a *= f.ratio_fx == RatioFx::Inside ? pay_off(r.known * X) : X * pay_off(r.known);
        return pts.back().t;
    }
    const std::uint32_t last = node_of_day_[end];
    if (last == kNone) throw bad("com fixing fora da grade: use event_nodes");
    o.kind = FlowKind::Ratio, o.option = f.option, o.strike = f.strike, o.w = sign, o.rfx = f.ratio_fx, o.x = r.x;
    auto with_fx = [&](std::vector<LogTerm> q) {  // e^{D_T}, vezes X do último fixing
        q.push_back({1.0, o.pay, false});
        if (f.ratio_fx != RatioFx::Fixed) q.push_back({1.0, last, true, kNone, r.y}), q.push_back({-1.0, last, false});
        return add_log(o.pay, q);
    };
    if (f.ratio_fx != RatioFx::Fixed) r.base = with_fx({});
    for (auto& s : r.spans) {
        auto at = [&](std::uint32_t n) { return with_fx({{1.0, n, true, kNone, r.x}, {-1.0, n, true, kNone, r.y}}); };
        if (s.left > 0) s.l_log = at(s.left);
        s.r_log = at(s.right);
    }
    if (!store) return pts.back().t;
    const GenericMarket& pm = mkt_.pricing ? *mkt_.pricing : mkt_;
    o.ratio = static_cast<std::uint32_t>(ratios_.size());
    if (f.option) o.cov = r.cov = cov_of(FlowKind::Ratio, {r.x, r.y}, r.fix, r.fix.back().day);
    ratio_var_.push_back(ratio_var<double>(r, pm, vols_of(pm).sigma, vols_of(mkt_).sigma, r.cov == kNone ? nullptr : &covs_[r.cov].var));
    const auto& v = ratio_var_.back();
    auto fixed = [](const std::vector<double>& a) { return std::vector<aad::Number>(a.begin(), a.end()); };
    ratio_const_.push_back({fixed(v.vc), fixed(v.h), fixed(v.vx), fixed(v.bridge)});
    ratios_.push_back(std::move(r));
    return pts.back().t;
}

// f(faixa de x, faixa de y, anos) para cada pedaço dos dias (d0, d1]
template <class F>
void GenericEngine::joint_pieces(const GenericMarket& m, std::size_t x, std::size_t y, int d0, int d1, F&& f) {
    const auto &ex = m.scalars[x].vol_shape.edges, &ey = m.scalars[y].vol_shape.edges;
    auto edge = [](const std::vector<double>& e, std::size_t b) { return b < e.size() ? static_cast<int>(std::lround(12.0 * e[b])) * kDaysPerBucket : std::numeric_limits<int>::max(); };
    for (std::size_t a = 0, b = 0; d0 < d1;) {
        while (edge(ex, a) <= d0) ++a;
        while (edge(ey, b) <= d0) ++b;
        const int e = std::min({edge(ex, a), edge(ey, b), d1});
        f(a, b, (e - d0) / double(kDaysPerYear));
        d0 = e;
    }
}

template <class T>
auto GenericEngine::ratio_var(const RatioFlow& r, const GenericMarket& m, const std::vector<std::vector<T>>& sigma, const std::vector<std::vector<T>>& simulated, const std::vector<T>* rates) const -> RatioVar<T> {
    RatioVar<T> o;
    const std::size_t n = r.fix.size();
    const double rho = m.corr.rho(m.scalars[r.x].name, m.scalars[r.y].name);
    o.vc.assign(nodes_.size() * n, T(0.0)), o.h = o.vc, o.vx.assign(nodes_.size(), T(0.0)), o.bridge.assign(n, T(0.0));
    const auto &sx = sigma[r.x], &sy = sigma[r.y];
    for (std::size_t i = 0; i < nodes_.size() && nodes_[i] < r.fix.back().day; ++i) {
        T vc(0.0), h(0.0), vx(0.0);
        int from = nodes_[i];
        for (std::size_t j = 0; j < n; ++j) {
            if (r.fix[j].day <= from) continue;
            joint_pieces(m, r.x, r.y, from, r.fix[j].day, [&](std::size_t a, std::size_t b, double tau) {
                const T cxy = sx[a] * sy[b] * rho, yy = sy[b] * sy[b];
                vc += (sx[a] * sx[a] + yy - 2.0 * cxy) * tau;
                h += (cxy - yy) * tau;
                vx += yy * tau;
            });
            from = r.fix[j].day;
            o.vc[i * n + j] = vc * r.vs, o.h[i * n + j] = h * r.vs;
            if (rates) o.vc[i * n + j] += (*rates)[covs_[r.cov].at(0, i, j)] * r.vs, o.h[i * n + j] += (*rates)[covs_[r.cov].at(1, i, j)] * r.vs;
        }
        o.vx[i] = vx * r.vs;
        if (rates) o.vx[i] += (*rates)[covs_[r.cov].at(2, i, 0)] * r.vs;
    }
    const double real = mkt_.corr.rho(mkt_.scalars[r.x].name, mkt_.scalars[r.y].name);  // o passado do caminho: a vol que o simulou
    for (std::size_t j = 0; j < n; ++j) {
        const auto& q = r.fix[j];
        if (q.a == q.b) continue;
        const T &a = simulated[r.x][seg_at_[r.x * nodes_.size() + q.a]], &b = simulated[r.y][seg_at_[r.y * nodes_.size() + q.a]];
        o.bridge[j] = (a * a + b * b - 2.0 * real * (a * b)) * bridge_time(q);
    }
    return o;
}

template <class T>
T GenericEngine::ratio_past(const Work<T>& w, const RatioFlow& r, const RatioVar<T>& v, std::size_t j) const {
    const auto& q = r.fix[j];
    const T *C = &w.S[r.x * nodes_.size()], *X = &w.S[r.y * nodes_.size()];
    if (q.a == q.b) return C[q.a] / X[q.a] * q.w;
    return aad::exp(aad::log(T(C[q.a] / X[q.a])) * (1.0 - q.u) + aad::log(T(C[q.b] / X[q.b])) * q.u + 0.5 * v.bridge[j]) * q.w;
}

template <class T>
T GenericEngine::ratio_value(Work<T>& w, const Flow& f, std::size_t i, const RatioVar<T>& v, RatioGrad* g) const {
    const RatioFlow& r = ratios_[f.ratio];
    const std::size_t n = r.fix.size(), N = nodes_.size();
    const int now = nodes_[i];
    const T& P = w.df[f.s_pay];
    const T B = f.rfx == RatioFx::Fixed ? T(P) : T(aad::exp(log_exponent(w, r.base, i)));
    T R(r.known);
    std::size_t j0 = 0;
    for (; j0 < n && r.fix[j0].day <= now; ++j0) R += ratio_past(w, r, v, j0);
    const bool inside = f.rfx == RatioFx::Inside;
    if (g) g->p.assign(n, 0.0), g->dp.assign(n, 0.0), g->dvc.assign(n, 0.0), g->dh.assign(n, 0.0), g->dR = g->dB = g->dP = g->dvx = 0.0;
    w.avg.resize(2 * n);
    T M(0.0), lnL(0.0), slope(0.0);
    int day0 = 0;
    for (std::size_t j = j0; j < n; ++j) {
        const auto& q = r.fix[j];
        if (j == j0 || q.span != r.fix[j - 1].span) {
            const auto& s = r.spans[q.span];
            const bool in = s.left <= i;
            day0 = in ? now : nodes_[s.left];
            lnL = in ? T(aad::log(T(w.S[r.x * N + i] / w.S[r.y * N + i] * B))) : log_exponent(w, s.l_log, i);
            slope = (log_exponent(w, s.r_log, i) - lnL) / double(nodes_[s.right] - day0);
        }
        w.avg[j] = aad::exp(lnL + slope * double(q.day - day0)) * q.w;
        M += w.avg[j];
        if (g) g->p[j] = value_of(w.avg[j]);
    }
    const T F = R * B + M;
    if (!f.option) {
        if (g) g->dR = f.a * value_of(B), g->dB = f.a * value_of(R), std::fill(g->dp.begin() + static_cast<std::ptrdiff_t>(j0), g->dp.end(), f.a);
    } else {
        const T Kp = f.strike * (inside ? P : B);
        auto intrinsic = [&]() -> T {
            const T pay = (F - Kp) * f.w;
            if (g && value_of(pay) > 0.0) {
                const double a = f.a * f.w;
                g->dR = a * value_of(B), g->dB = a * (value_of(R) - (inside ? 0.0 : f.strike)), g->dP = inside ? -a * f.strike : 0.0;
                std::fill(g->dp.begin() + static_cast<std::ptrdiff_t>(j0), g->dp.end(), a);
            }
            return aad::positive_part(pay) * f.a;
        };
        if (j0 == n) return intrinsic();
        const T K = inside ? Kp : T((f.strike - R) * B), Y = inside ? F : M;
        if (value_of(K) <= 0.0) return intrinsic();  // o que fixou já passou do strike
        // segundo momento: q_j = p_j e^{h_j} (Inside) ou p_j;  sum_jk q_j q_k e^{vc_min(j,k)}
        const T *vc = &v.vc[i * n], *h = &v.h[i * n];
        T* q = &w.avg[n];
        T sum(0.0), S(0.0), ex(1.0);
        for (std::size_t j = n; j-- > j0;) {
            q[j] = inside ? T(w.avg[j] * aad::exp(h[j])) : T(w.avg[j]);
            S += q[j] * (q[j] + 2.0 * sum) * (inside ? T(aad::exp(vc[j])) : minus_one(vc[j]));
            sum += q[j];
        }
        const T rb = R * B;
        T var(0.0), S2(0.0);
        if (inside) {
            ex = aad::exp(v.vx[i]);
            S2 = ex * (rb * rb + 2.0 * rb * sum + S);
            var = aad::log(T(S2 / (Y * Y)));
        } else {
            var = aad::log(T(1.0 + S / (Y * Y)));
        }
        if (value_of(var) <= 1e-14) return intrinsic();
        const T sd = aad::sqrt(var), d1 = aad::log(T(Y / K)) / sd + 0.5 * sd;
        const T N1 = aad::normal_cdf(T(d1 * f.w)), N2 = aad::normal_cdf(T((d1 - sd) * f.w));
        const T V = (Y * N1 - K * N2) * (f.a * f.w);
        if (g) {
            const double y = value_of(Y), a = f.a * f.w, dY0 = a * value_of(N1), dK = -a * value_of(N2), d = value_of(d1);
            const double dvar = f.a * y * std::exp(-0.5 * d * d) * 0.3989422804014327 / (2.0 * value_of(sd));
            const double s = value_of(S), e = value_of(ex), rB = value_of(rb), all = value_of(sum);
            const double dS = inside ? dvar * e / value_of(S2) : dvar / (y * y + s);  // dV / dS
            const double dY = dY0 + dvar * (inside ? -2.0 / y : -2.0 * s / (y * (y * y + s)));
            const double drb = inside ? dY + dS * 2.0 * (rB + all) : 0.0;
            g->dR = inside ? drb * value_of(B) : -dK * value_of(B);
            g->dB = inside ? drb * value_of(R) : dK * (f.strike - value_of(R));
            g->dP = inside ? dK * f.strike : 0.0;
            g->dvx = inside ? dvar : 0.0;
            double tail = all, head = 0.0;
            for (std::size_t j = j0; j < n; ++j) {
                const double qj = value_of(q[j]), em = inside ? std::exp(value_of(vc[j])) : std::expm1(value_of(vc[j]));
                const double lnq = qj * dS * 2.0 * ((inside ? rB : 0.0) + em * tail + head);
                tail -= qj, head += em * qj;
                g->dp[j] = dY + lnq / g->p[j];
                if (inside) g->dh[j] = lnq;
                g->dvc[j] = dS * qj * (qj + 2.0 * tail) * (inside ? em : em + 1.0);
            }
        }
        return V;
    }
    return F * f.a;
}

// Reverso: log_scatter(índice em logs_, dV/d ln), dlnP, dlnS e dvol(ativo, faixa, valor)
template <class LogScatter, class DlnP, class DlnS, class Dvol, class Dcov>
void GenericEngine::scatter_ratio(Work<double>& w, const Flow& f, std::size_t i, bool vega, LogScatter&& dlog, DlnP&& dlnP, DlnS&& dlnS, Dvol&& dvol, Dcov&& dcov) const {
    const RatioFlow& r = ratios_[f.ratio];
    const RatioVar<double>& v = ratio_var_[f.ratio];
    thread_local RatioGrad g;
    ratio_value(w, f, i, v, &g);
    const std::size_t n = r.fix.size(), N = nodes_.size();
    const int now = nodes_[i];
    const double P = w.df[f.s_pay], B = f.rfx == RatioFx::Fixed ? P : std::exp(log_exponent(w, r.base, i));
    const double rho = mkt_.corr.rho(mkt_.scalars[r.x].name, mkt_.scalars[r.y].name);
    double base = g.dB * B, spot = 0.0;
    auto dc = [&](std::size_t node, double e) { dlnS(r.x, node, e), dlnS(r.y, node, -e); };
    std::size_t j = 0;
    for (; j < n && r.fix[j].day <= now; ++j) {
        const auto& q = r.fix[j];
        const double e = g.dR * ratio_past(w, r, v, j);
        if (e == 0.0) continue;
        dc(q.a, (1.0 - q.u) * e);
        if (q.a == q.b) continue;
        dc(q.b, q.u * e);
        if (!vega) continue;
        const std::size_t a = seg_at_[r.x * N + q.a], b = seg_at_[r.y * N + q.a];
        const double sx = step_sigma(r.x, q.a), sy = step_sigma(r.y, q.a), k = e * bridge_time(q);
        dvol(r.x, a, k * (sx - rho * sy)), dvol(r.y, b, k * (sy - rho * sx));
    }
    double gl = 0.0, gr = 0.0;
    for (; j < n; ++j) {
        const auto& q = r.fix[j];
        const auto& s = r.spans[q.span];
        const int day0 = std::max(now, nodes_[s.left]);
        const double e = g.dp[j] * g.p[j], y = double(q.day - day0) / (nodes_[s.right] - day0);
        gl += (1.0 - y) * e, gr += y * e;
        if (vega && g.dvc[j] != 0.0) dcov(0, j, r.vs * g.dvc[j]);
        if (vega && g.dh[j] != 0.0) dcov(1, j, r.vs * g.dh[j]);
        if (vega && (g.dvc[j] != 0.0 || g.dh[j] != 0.0))
            joint_pieces(mkt_, r.x, r.y, now, q.day, [&](std::size_t a, std::size_t b, double tau) {
                const double sx = sg_[sig_begin_[r.x] + a], sy = sg_[sig_begin_[r.y] + b];
                dvol(r.x, a, r.vs * tau * (g.dvc[j] * 2.0 * (sx - rho * sy) + g.dh[j] * rho * sy));
                dvol(r.y, b, r.vs * tau * (g.dvc[j] * 2.0 * (sy - rho * sx) + g.dh[j] * (rho * sx - 2.0 * sy)));
            });
        if (j + 1 < n && r.fix[j + 1].span == q.span) continue;
        dlog(s.r_log, gr);
        if (s.left > i) dlog(s.l_log, gl);
        else spot += gl, base += gl;
        gl = gr = 0.0;
    }
    if (vega && g.dvx != 0.0) dcov(2, 0, r.vs * g.dvx);
    if (vega && g.dvx != 0.0)
        joint_pieces(mkt_, r.x, r.y, now, r.fix.back().day, [&](std::size_t, std::size_t b, double tau) { dvol(r.y, b, r.vs * g.dvx * 2.0 * sg_[sig_begin_[r.y] + b] * tau); });
    if (spot != 0.0) dc(i, spot);
    if (f.rfx == RatioFx::Fixed) dlnP(f.s_pay, base);
    else dlog(r.base, base);
    if (g.dP != 0.0) dlnP(f.s_pay, g.dP * P);
}

template <class T>
T GenericEngine::daily_past(const Work<T>& w, std::uint32_t x, const AsianFlow::Fix& q, const T& bridge) const {
    const T* S = &w.S[x * nodes_.size()];
    if (q.a == q.b) return S[q.a] * q.w;
    return aad::exp(aad::log(S[q.a]) * (1.0 - q.u) + aad::log(S[q.b]) * q.u + bridge * 0.5) * q.w;
}

// max( +-(D + sum p - sum r), 0 ), com p_j e r_j lognormais. O D já fixado vai para o lado em que é positivo:
//   A = sum p + max(D, 0),  B = sum r + max(-D, 0),  var( ln A/B ) pelos segundos momentos exatos
template <class T>
T GenericEngine::daily_value(Work<T>& w, const Flow& f, std::size_t i, const DailyVar<T>& v, DailyGrad* g) const {
    const DailyFlow& d = dailies_[f.ratio];
    const std::size_t n = d.u.fix.size(), N = nodes_.size();
    const int now = nodes_[i];
    const T& P = w.df[f.s_pay];
    if (g) g->dD = 0.0, g->eu.assign(n, 0.0), g->ev = g->eu, g->du = g->eu, g->dv = g->eu, g->duv = g->eu;
    T D(d.known * f.known);
    std::size_t j0 = 0;
    for (; j0 < n && d.u.fix[j0].day <= now; ++j0) D += daily_past(w, d.x, d.u.fix[j0], v.bu[j0]) - daily_past(w, d.y, d.v.fix[j0], v.bv[j0]);
    w.avg.resize(2 * n);
    T *p = w.avg.data(), *r = p + n;
    T A(0.0), B(0.0);
    const T lnC = aad::log(w.S[d.x * N + i]), lnX = aad::log(w.S[d.y * N + i]);
    SpanLine<T> lu{}, lv{};
    for (std::size_t j = j0; j < n; ++j) {
        const auto &a = d.u.fix[j], &b = d.v.fix[j];
        if (j == j0 || a.span != d.u.fix[j - 1].span) lu = span_line(w, f, d.u.spans[a.span], i, lnC), lv = span_line(w, f, d.v.spans[b.span], i, lnX);
        p[j] = aad::exp(lu.lnL + lu.slope * double(a.day - lu.day0)) * a.w, r[j] = aad::exp(lv.lnL + lv.slope * double(b.day - lv.day0)) * b.w;
        if (f.lag != kNone) p[j] *= lag_factor(w, f.lag, i, j);
        if (f.lag_y != kNone) r[j] *= lag_factor(w, f.lag_y, i, j);
        A += p[j], B += r[j];
    }
    auto intrinsic = [&]() -> T {
        const T pay = (D + A - B) * f.w;
        if (g && value_of(pay) > 0.0) {
            g->dD = value_of(P) * f.a * f.w;
            for (std::size_t j = j0; j < n; ++j) g->eu[j] = g->dD * value_of(p[j]), g->ev[j] = -g->dD * value_of(r[j]);
        }
        return P * aad::positive_part(pay) * f.a;
    };
    if (j0 == n) return intrinsic();
    const T *gu = &v.gu[i * n], *gv = &v.gv[i * n], *guv = &v.guv[i * n];
    T Qu(0.0), Qv(0.0), Q(0.0), tp(0.0), tr(0.0);
    for (std::size_t j = n; j-- > j0;) {
        Qu += p[j] * (p[j] + 2.0 * tp) * gu[j], Qv += r[j] * (r[j] + 2.0 * tr) * gv[j];
        Q += (p[j] * (r[j] + tr) + r[j] * tp) * guv[j];
        tp += p[j], tr += r[j];
    }
    const bool up = value_of(D) > 0.0;
    const T a = up ? T(A + D) : A, b = up ? B : T(B - D);
    const T ku = Qu / (a * a), kv = Qv / (b * b), k = Q / (a * b);
    const T var = aad::log(T(1.0 + ku)) + aad::log(T(1.0 + kv)) - 2.0 * aad::log(T(1.0 + k));
    if (value_of(var) <= kNoVar * value_of(gu[n - 1])) return intrinsic();
    const T sd = aad::sqrt(var), d1 = aad::log(T(a / b)) / sd + 0.5 * sd;
    const T N1 = aad::normal_cdf(T(d1 * f.w)), N2 = aad::normal_cdf(T((d1 - sd) * f.w));
    if (g) {
        const double c = value_of(P) * f.a, a0 = value_of(a), b0 = value_of(b), z = value_of(d1);
        const double dvar = c * a0 * std::exp(-0.5 * z * z) * 0.3989422804014327 / (2.0 * value_of(sd));
        const double hu = dvar / (1.0 + value_of(ku)), hv = dvar / (1.0 + value_of(kv)), h = -2.0 * dvar / (1.0 + value_of(k));
        const double dA = c * f.w * value_of(N1) - (2.0 * hu * value_of(ku) + h * value_of(k)) / a0;
        const double dB = -c * f.w * value_of(N2) - (2.0 * hv * value_of(kv) + h * value_of(k)) / b0;
        const double qu = hu / (a0 * a0), qv = hv / (b0 * b0), q = h / (a0 * b0);  // dV / dQ
        g->dD = up ? dA : -dB;
        double tailp = value_of(tp), tailr = value_of(tr), pu = 0.0, ruv = 0.0, puv = 0.0, rv = 0.0;
        for (std::size_t j = j0; j < n; ++j) {
            const double pj = value_of(p[j]), rj = value_of(r[j]), u = value_of(gu[j]), x = value_of(gv[j]), y = value_of(guv[j]);
            g->eu[j] = pj * (dA + 2.0 * qu * (pu + u * tailp) + q * (ruv + y * tailr));
            g->ev[j] = rj * (dB + 2.0 * qv * (rv + x * tailr) + q * (puv + y * tailp));
            tailp -= pj, tailr -= rj;
            g->du[j] = qu * pj * (pj + 2.0 * tailp), g->dv[j] = qv * rj * (rj + 2.0 * tailr), g->duv[j] = q * (pj * (rj + tailr) + rj * tailp);
            pu += u * pj, rv += x * rj, puv += y * pj, ruv += y * rj;
        }
    }
    return P * (a * N1 - b * N2) * (f.a * f.w);
}

// Reverso: dlnP, dlnS e dvol(ativo, faixa, valor)
template <class DlnP, class DlnS, class Dvol, class Dcov, class Dlag>
void GenericEngine::scatter_daily(Work<double>& w, const Flow& f, std::size_t i, bool vega, DlnP&& dlnP, DlnS&& dlnS, Dvol&& dvol, Dcov&& dcov, Dlag&& dlag) const {
    const DailyFlow& d = dailies_[f.ratio];
    const DailyVar<double>& v = daily_var_[f.ratio];
    thread_local DailyGrad g;
    const double V = daily_value(w, f, i, v, &g);
    if (g.dD == 0.0 && V == 0.0) return;
    dlnP(f.s_pay, V);
    const std::size_t n = d.u.fix.size(), N = nodes_.size();
    const int now = nodes_[i];
    std::size_t j0 = 0;
    auto to_past = [&](std::uint32_t x, const AsianFlow::Fix& q, double e) {
        dlnS(x, q.a, (1.0 - q.u) * e);
        if (q.a == q.b) return;
        dlnS(x, q.b, q.u * e);
        if (vega) dvol(x, seg_at_[x * N + q.a], e * q.var * step_sigma(x, q.a));
    };
    for (; j0 < n && d.u.fix[j0].day <= now; ++j0) {
        to_past(d.x, d.u.fix[j0], g.dD * daily_past(w, d.x, d.u.fix[j0], v.bu[j0]));
        to_past(d.y, d.v.fix[j0], -g.dD * daily_past(w, d.y, d.v.fix[j0], v.bv[j0]));
    }
    auto to_future = [&](std::uint32_t x, const AsianFlow& a, const std::vector<double>& e) {
        double gl = 0.0, gr = 0.0, all = 0.0;
        for (std::size_t j = j0; j < n; ++j) {
            const auto& q = a.fix[j];
            const auto& s = a.spans[q.span];
            const int day0 = std::max(now, nodes_[s.left]);
            const double y = double(q.day - day0) / (nodes_[s.right] - day0);
            gl += (1.0 - y) * e[j], gr += y * e[j], all += e[j];
            if (j + 1 < n && a.fix[j + 1].span == q.span) continue;
            if (s.left > i) dlnP(s.l_for, gl), dlnP(s.l_dom, -gl);
            dlnP(s.r_for, gr), dlnP(s.r_dom, -gr);
            gl = gr = 0.0;
        }
        if (all != 0.0) dlnS(x, i, all);
    };
    to_future(d.x, d.u, g.eu), to_future(d.y, d.v, g.ev);
    if (!vega) return;
    for (std::size_t j = j0; j < n; ++j) dlag(f.lag, j, -g.eu[j]), dlag(f.lag_y, j, -g.ev[j]);
    const double rho = mkt_.corr.rho(mkt_.scalars[d.x].name, mkt_.scalars[d.y].name);
    for (std::size_t j = j0; j < n; ++j) {
        const double du = g.du[j] * (1.0 + v.gu[i * n + j]), dv = g.dv[j] * (1.0 + v.gv[i * n + j]), dc = g.duv[j] * (1.0 + v.guv[i * n + j]);
        if (du == 0.0 && dv == 0.0 && dc == 0.0) continue;
        dcov(0, j, d.vs * du), dcov(1, j, d.vs * dv), dcov(2, j, d.vs * dc);
        joint_pieces(mkt_, d.x, d.y, now, d.u.fix[j].day, [&](std::size_t a, std::size_t b, double tau) {
            const double sx = sg_[sig_begin_[d.x] + a], sy = sg_[sig_begin_[d.y] + b];
            dvol(d.x, a, d.vs * tau * (2.0 * du * sx + dc * rho * sy)), dvol(d.y, b, d.vs * tau * (2.0 * dv * sy + dc * rho * sx));
        });
    }
}

}  // namespace qf::xa::gmc
