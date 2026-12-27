#pragma once
// AAD COMPLETO (fita): entradas | MARCA | um caminho por vez (simulação + preço + CSA).

#include <vector>

#include "aad/gradient.hpp"
#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

struct GenericEngine::TapeInputs {
    std::vector<std::vector<aad::Number>> curve;
    std::vector<aad::Number> S0, lnS0;
    TapeVol vol;
    std::vector<aad::Number> edge;
    TapeInputs(const GenericEngine& e, const State& s) : curve(e.mkt_.curves.size()), S0(s.scalar.size()), lnS0(S0) {
        for (std::size_t c = 0; c < curve.size(); ++c)
            for (std::size_t j = 0; e.curve_on_[c] && j < e.Mact_; ++j) {
                curve[c].emplace_back(s.curve[c][j]);
                curve[c].back().put_on_tape();
            }
        for (std::size_t x = 0; x < S0.size(); ++x)
            if (e.scalar_on_[x]) {
                S0[x] = aad::Number(s.scalar[x]);
                S0[x].put_on_tape();
                lnS0[x] = aad::log(S0[x]);
            }
        auto edges = [&](auto&& var) {
            edge = e.exercise_edges<aad::Number>([&](std::size_t c, std::size_t j) { return e.mkt_.curves[c].derived() ? curve[e.mkt_.base_of(c)][j] + curve[c][j] : aad::Number(curve[c][j]); }, var);
        };
        if (!e.cfg_.vega) {
            edges([&](std::size_t x, int a, int b) { return aad::Number(e.price_variance(x, a, b)); });
            return;
        }
        for (std::size_t c = 0; c < curve.size(); ++c) {
            const auto& cv = e.mkt_.curves[c];
            vol.vol.curve.emplace_back();
            for (const auto& row : cv.vol) {
                auto& v = vol.vol.curve.back().emplace_back(row.begin(), row.end());
                for (std::size_t d = 1; e.curve_on_[c] && d < e.Mact_; ++d) v[d].put_on_tape();
            }
        }
        for (const auto& x : e.mkt_.scalars) {
            vol.vol.scalar.emplace_back(x.vol);
            vol.vol.scalar.back().put_on_tape();
            auto& g = vol.vol.sigma.emplace_back();
            for (double q : x.vol_shape.values) g.push_back(vol.vol.scalar.back() * q);
            if (g.empty()) g.push_back(vol.vol.scalar.back());
        }
        for (std::size_t c = 0; c < curve.size(); ++c) {
            const auto& cv = e.mkt_.curves[c];
            if (!e.curve_on_[c] || cv.derived())
                vol.mu.emplace_back();
            else if (cv.drift == CurveDrift::Provided)
                vol.mu.emplace_back(cv.mu.begin(), cv.mu.end());
            else
                vol.mu.push_back(e.drift_of<aad::Number>(c, vol.vol));
        }
        for (const auto& l : e.logs_) vol.K.push_back(e.log_convexity<aad::Number>(e.mkt_, l.terms, vol.vol));
        for (const auto& q : e.covs_) {
            vol.cov.push_back(e.rate_cov<aad::Number>(e.mkt_, q, vol.vol));
            if (q.kind == FlowKind::Scalar)
                for (auto& c : vol.cov.back()) c = aad::exp(aad::Number(-c));
        }
        for (const auto& r : e.ratios_) vol.ratio.push_back(e.ratio_var<aad::Number>(r, e.mkt_, vol.vol.sigma, vol.vol.sigma, r.cov == kNone ? nullptr : &vol.cov[r.cov]));
        for (const auto& q : e.caplets_) vol.rate.push_back(e.rate_variance<aad::Number>(e.mkt_, q, vol.vol.curve[q.c]));
        for (const auto& q : e.forwards_) vol.fwd.push_back(e.forward_variance<aad::Number>(e.mkt_, q.x, q.end, vol.vol));
        for (const auto& d : e.dailies_) vol.daily.push_back(e.daily_var<aad::Number>(d, e.mkt_, vol.vol.sigma, vol.vol.sigma, d.cov == kNone ? nullptr : &vol.cov[d.cov]));
        edges([&](std::size_t x, int a, int b) { return e.variance(vol.vol.sigma[x], x, a, b); });
    }
};

struct GenericEngine::TapeRunner {
    const GenericEngine& e;
    aad::Tape tape;
    aad::TapeScope scope;
    TapeInputs in;
    Work<aad::Number> w;
    TapeRunner(const GenericEngine& en, const State& s) : e(en), scope(tape), in(en, s), w(en) {
        if (e.cfg_.vega) w.tv = &in.vol;
        w.edge = in.edge;
        tape.set_mark();
    }

    Vec path(std::size_t s, Acc& acc) {
        tape.rewind_to_mark();
        e.draw(w, s);
        for (std::size_t c = 0; c < in.curve.size(); ++c)
            if (e.curve_on_[c]) (e.mkt_.curves[c].derived() ? w.spread[c] : w.f[c]) = in.curve[c];
        w.lnS = in.lnS0;
        e.reset(w);
        auto xva = e.forward_t(w, s, &acc, nullptr, nullptr, nullptr);
        Vec v;
        for (std::size_t m = 0; m < kMeasures; ++m) {
            harvest(xva[m], m, acc.tape);
            v[m] = xva[m].value();
        }
        return v;
    }
    // Uma passada reversa por medida; os adjuntos antes da marca vão para o acumulador do lote
    void harvest(aad::Number& y, std::size_t m, std::vector<Vec>& out) {
        if (out.size() < tape.mark()) out.resize(tape.mark(), Vec{});
        if (!y.active()) return;
        tape.reset_adjoints();
        y.adjoint() = 1.0;
        tape.propagate_to_mark();
        for (std::size_t i = 0; i < out.size(); ++i) out[i][m] += tape.adjoint(static_cast<aad::Index>(i));
    }
};

}  // namespace qf::xa::gmc
