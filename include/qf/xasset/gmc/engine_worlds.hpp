#pragma once
// Extinguisher, CDS e salto do câmbio: um netting set por estado das referências.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "qf/xasset/gmc/engine_work.hpp"

namespace qf::xa::gmc {

inline std::vector<double> GenericEngine::merged_edges(const StepCurve& a, const StepCurve& b) {
    std::vector<double> e = a.edges;
    e.insert(e.end(), b.edges.begin(), b.edges.end());
    std::sort(e.begin(), e.end());
    e.erase(std::unique(e.begin(), e.end()), e.end());
    return e;
}

// hazard do choque comum: min(joint x hazard do cliente, hazard da referência)
inline StepCurve GenericEngine::common_shock(const StepCurve& client, const Extinguisher& x) {
    StepCurve c{merged_edges(client, x.hazard), {}};
    for (std::size_t b = 0; b <= c.edges.size(); ++b) {
        const double t = b ? c.edges[b - 1] : 0.0;
        c.values.push_back(std::min(x.joint * client.at(t), x.hazard.at(t)));
    }
    return c;
}

// Fator do câmbio em t, num fluxo que fixa em T, dado o estado da referência. `common`: hazard do choque comum.
//   Alive  antes de fixar, exp(-J H(t)): o forward conta o salto que ainda pode vir. Depois, o que estava em T
//   Joint  o mesmo vezes (1 + J), a menos que já tenha fixado
//   Gone   o salto foi num instante u < t que ninguém guarda: média sobre u. Preserva o forward; perde só a
//          dispersão de exp(-J H(u)) entre os instantes possíveis
inline double GenericEngine::jump_factor(const Reference& r, const StepCurve& common, char state, double t, double T) {
    const double J = r.x.fx_jump.size, s = std::max(std::min(t, T), 0.0);
    const StepCurve& h = r.x.hazard;
    const double A = std::exp(-J * h.integral(s));
    if (state == 0) return A;
    if (state == 1) return t < T - 1e-9 ? A * (1.0 + J) : A;
    auto idio = [&](double u) { return h.integral(u) - common.integral(u); };  // com o cliente vivo
    const double all = -std::expm1(-idio(t));
    if (all < 1e-14) return A * (1.0 + J);
    double sum = 0.0, a = 0.0;
    for (std::size_t b = 0; b <= common.edges.size() && a < s; ++b) {
        const double e = b < common.edges.size() ? std::min(common.edges[b], s) : s;
        const double hi = h.at(a) - common.at(a), k = hi + J * h.at(a), dt = e - a;
        sum += std::exp(-idio(a) - J * h.integral(a)) * hi * (std::fabs(k * dt) < 1e-12 ? dt : -std::expm1(-k * dt) / k);
        a = e;
    }
    return ((1.0 + J) * sum + A * (std::exp(-idio(s)) - std::exp(-idio(t)))) / all;
}

// Posição em phi_ do fator de um fluxo do ativo x que fixa em T. Um extinguisher já traz o da sua referência.
inline std::uint32_t GenericEngine::phi_index(std::size_t n, const Role& role, const GenericTrade& t, std::size_t x, double T, std::optional<double> reset, bool nobody) {
    const World& w = worlds_[n];
    const auto& refs = refs_[w.book];
    std::vector<double> v(nodes_.size(), 1.0);
    bool any = false;
    for (std::size_t r = 0; r < refs.size(); ++r) {
        const auto& q = refs[r].x;
        if (!q.fx_jump.on() || !follows(mkt_.scalars[x].name, q.fx_jump.scalar) || (t.extinguisher && t.extinguisher->name == q.name)) continue;
        any = true;
        const StepCurve common = common_shock(book_[w.book].hazard, q);
        const char state = nobody ? char(0) : role.before && w.state[r] == 1 ? char(0) : w.state[r];
        for (std::uint32_t i = 0; i < nodes_.size(); ++i) {
            v[i] *= jump_factor(refs[r], common, state, node_time(i), T);
            if (reset) v[i] /= jump_factor(refs[r], common, state, node_time(i), *reset);
        }
    }
    if (!any) return kNone;
    const auto [it, fresh] = phi_at_.emplace(v, static_cast<std::uint32_t>(phi_.size()));
    if (fresh) phi_.insert(phi_.end(), v.begin(), v.end());
    return it->second;
}

// V(phi S; K) = phi V(S; K / phi): o fluxo de sempre, com outra quantidade e outro strike
inline auto GenericEngine::at_node(const Flow& f, std::size_t i, Flow& tmp) const -> const Flow& {
    if (f.phi == kNone) return f;
    const double p = phi_[f.phi + i];
    tmp = f;
    if (f.kind == FlowKind::Ratio && f.rfx == RatioFx::Outside) {  // o strike já está fora do câmbio
        tmp.a *= p;
        return tmp;
    }
    if (f.kind == FlowKind::Daily) {  // o strike é em US$: só o que já fixou, em R$, não salta
        tmp.a *= p, tmp.known /= p;
        return tmp;
    }
    tmp.a *= p, tmp.strike /= p, tmp.known /= p, tmp.level /= p;  // a barreira também vê o salto daqui para a frente
    return tmp;
}

inline auto GenericEngine::at_node(const FloatFlow& f, std::size_t i, FloatFlow& tmp) const -> const FloatFlow& {
    if (f.phi == kNone) return f;
    tmp = f;
    tmp.a *= phi_[f.phi + i], tmp.b *= phi_[f.phi + i];
    return tmp;
}

// O ativo salta quando `fx` salta?
inline bool GenericEngine::follows(const std::string& scalar, const std::string& fx) const {
    return scalar == fx || (!scalar.empty() && mkt_.scalars[mkt_.scalar(scalar)].jumps_with == fx);
}

inline bool GenericEngine::touches(const GenericTrade& t, const std::string& scalar) const {
    return std::any_of(t.flows.begin(), t.flows.end(), [&](const auto& f) { return follows(f.scalar, scalar) && (f.per.empty() || f.ratio_fx != RatioFx::Fixed); }) ||
           std::any_of(t.floats.begin(), t.floats.end(), [&](const auto& l) { return l.scalar == scalar; });
}

inline void GenericEngine::make_worlds() {
    const std::size_t S = book_.size();
    refs_.resize(S);
    std::vector<GenericNettingSet> extra;
    std::vector<World> extra_worlds;
    std::vector<std::vector<Role>> extra_roles;
    for (std::size_t s = 0; s < S; ++s) {
        const auto& ns = book_[s];
        if (ns.trades.empty()) throw std::invalid_argument("Netting set " + ns.id + ": sem trades");
        auto& refs = refs_[s];
        std::map<std::string, std::size_t> at;
        auto check_jump = [&](const FxJump& j, const std::string& who) {
            if (!j.on()) return;
            if (cfg_.funding == FundingScope::Portfolio) throw std::invalid_argument(who + ": salto do cambio pede FundingScope::NettingSet");
            if (!(j.size > -1.0 && j.size <= 10.0) || !mkt_.scalars[mkt_.scalar(j.scalar)].drift.rate_differential)
                throw std::invalid_argument(who + ": salto do cambio pede tamanho acima de -100% e um ativo com RateDifferential");
        };
        check_jump(ns.fx_jump, "Netting set " + ns.id);
        if (ns.fx_jump.on()) {  // a contraparte é uma referência mesmo sem extinguisher
            Extinguisher x;
            x.hazard = ns.hazard, x.joint = 1.0, x.lgd = ns.lgd, x.fx_jump = ns.fx_jump;
            at.emplace("", 0), refs.push_back({x, true});
        }
        auto note = [&](Extinguisher x, const std::string& who, bool margin) {
            auto bad = [&](const std::string& m) { return std::invalid_argument(who + ": extinguisher " + m); };
            if (cfg_.funding == FundingScope::Portfolio) throw bad("pede FundingScope::NettingSet");
            if (x.own() && x.fx_jump.on()) throw bad("do cliente com salto proprio: o salto fica no netting set");
            if (x.own()) x.hazard = ns.hazard, x.joint = 1.0, x.lgd = ns.lgd, x.fx_jump = ns.fx_jump;
            check_jump(x.fx_jump, who);
            if (x.hazard.values.empty() || x.hazard.values.size() != x.hazard.edges.size() + 1) throw bad("sem a hazard da referencia " + x.name);
            if (std::any_of(x.hazard.values.begin(), x.hazard.values.end(), [](double h) { return !(h >= 0.0); })) throw bad("com hazard negativa");
            if (!(x.joint >= 0.0 && x.joint <= 1.0 && x.recovery >= 0.0 && x.recovery <= 1.0)) throw bad("com joint ou recovery fora de 0 a 1");
            const auto [it, fresh] = at.emplace(x.name, refs.size());
            if (fresh) refs.push_back({x, false});
            Reference& r = refs[it->second];
            if (r.x.joint != x.joint || !(r.x.fx_jump == x.fx_jump) || r.x.hazard.edges != x.hazard.edges || r.x.hazard.values != x.hazard.values)
                throw bad("com a referencia " + x.name + " definida de dois jeitos no netting set");
            r.joint_world = r.joint_world || (x.joint > 0.0 && (x.recovery > 0.0 || x.fx_jump.on() || margin));
        };
        for (const auto& x : ns.references) note(x, "Netting set " + ns.id, ns.csa.has_value());
        for (const auto& t : ns.trades)
            if (t.extinguisher) note(*t.extinguisher, "Trade " + t.id, ns.csa || t.csa);
        for (const auto& t : ns.trades) {
            if (!t.reference) continue;
            const auto& q = *t.reference;
            auto bad = [&](const std::string& m) { return std::invalid_argument("Trade " + t.id + ": referencia de credito " + m); };
            if (cfg_.funding == FundingScope::Portfolio) throw bad("pede FundingScope::NettingSet");
            if (t.extinguisher) throw bad("nao combina com extinguisher");
            const auto& cv = mkt_.curves[mkt_.curve(q.curve)];
            if (cv.credit_of.empty() || cv.derived()) throw bad("pede uma curva de hazard: " + q.curve);
            if (!(q.joint >= 0.0 && q.joint <= 1.0)) throw bad("com joint fora de 0 a 1");
            Extinguisher x;
            x.name = "CDS:" + q.curve, x.joint = q.joint;
            for (std::size_t j = 0; j < cv.f0.size(); ++j) {  // a de hoje: só limita o choque comum
                if (j) x.hazard.edges.push_back(j / 12.0);
                x.hazard.values.push_back(cv.f0[j]);
            }
            const auto [it, fresh] = at.emplace(x.name, refs.size());
            if (fresh) refs.push_back({x, q.joint > 0.0, q.curve});
            if (refs[it->second].x.joint != q.joint) throw bad(q.curve + " com dois valores de joint no netting set");
        }
        if (refs.size() > 3) throw std::invalid_argument("Netting set " + ns.id + ": no maximo 3 referencias de credito");
        std::size_t n = 1;
        for (std::size_t k = 0; k < refs.size(); ++k) n *= 3;
        for (std::size_t c = 0; c < n; ++c) {
            World w;
            w.book = s;
            bool use = true;
            for (std::size_t k = 0, q = c; k < refs.size(); ++k, q /= 3) {
                w.state.push_back(static_cast<char>(q % 3));
                use = use && (q % 3 != 1 || refs[k].joint_world);
                use = use && !(q % 3 == 2 && refs[k].x.own() && refs[k].joint_world);  // peso zero
            }
            if (!use) continue;
            GenericNettingSet out = ns;
            out.trades.clear();
            std::vector<Role> roles;
            auto jumps_now = [&](const GenericTrade& t) {  // o câmbio dele salta junto com o default do cliente
                for (std::size_t k = 0; k < refs.size(); ++k)
                    if (w.state[k] == 1 && refs[k].x.fx_jump.on() && touches(t, refs[k].x.fx_jump.scalar)) return true;
                return false;
            };
            for (const auto& t : ns.trades) {
                const char st = t.reference ? w.state[at.at("CDS:" + t.reference->curve)] : t.extinguisher ? w.state[at.at(t.extinguisher->name)] : char(0);
                if (st == 2) continue;
                if (st == 1 && t.reference) {  // colateral de antes do default, exposição de depois: a proteção vence na hora
                    if (ns.csa || t.csa) roles.push_back({0.0, true, true}), out.trades.push_back(t);
                    GenericTrade due;
                    due.id = t.id;
                    GenericFlow f;
                    f.curve = mkt_.numeraire, f.amount = t.reference->payoff, f.scalar = t.reference->scalar, f.cash = true;
                    for (const auto& q : t.flows) f.t_pay = std::max(f.t_pay, q.t_pay);
                    due.flows.push_back(std::move(f));
                    roles.push_back({1.0, false, false}), out.trades.push_back(std::move(due));
                    continue;
                }
                GenericTrade x = t.extinguisher ? surviving(t, refs[at.at(t.extinguisher->name)].x) : t;
                if (st == 1) {  // a recovery é sobre o valor de antes
                    roles.push_back({t.extinguisher->recovery, true, true});
                } else if (jumps_now(t) && (ns.csa || t.csa)) {  // colateral de antes do salto, exposição de depois
                    roles.push_back({0.0, true, true});
                    out.trades.push_back(x);
                    roles.push_back({1.0, false, false});
                } else {
                    roles.push_back({});
                }
                out.trades.push_back(std::move(x));
            }
            if (out.trades.empty()) continue;  // nada vale nada neste mundo
            if (c == 0) {
                sets_.push_back(std::move(out)), worlds_.push_back(std::move(w)), roles_.push_back(std::move(roles));
            } else {
                for (const char st : w.state)
                    if (st == 2) out.balance.reset();  // o saldo de hoje é o do mundo em que todas vivem
                extra.push_back(std::move(out)), extra_worlds.push_back(std::move(w)), extra_roles.push_back(std::move(roles));
            }
        }
    }
    // os S primeiros são os netting sets como estão hoje; os outros vêm depois
    for (std::size_t k = 0; k < extra.size(); ++k)
        sets_.push_back(std::move(extra[k])), worlds_.push_back(std::move(extra_worlds[k])), roles_.push_back(std::move(extra_roles[k]));
}

// Cada fluxo vezes a sobrevivência até o pagamento. Os períodos se separam porque a perna CDI só telescopa sem ela.
// Com salto do câmbio, o trade só paga se ele ainda não veio: o forward em T é o de mercado vezes exp(-J H(T)).
inline GenericTrade GenericEngine::surviving(const GenericTrade& t, const Extinguisher& ref) const {
    StepCurve h = ref.hazard;
    auto A = [&](double u) { return ref.fx_jump.on() ? std::exp(-ref.fx_jump.size * ref.hazard.integral(std::max(u, 0.0))) : 1.0; };
    auto quanto = [&](GenericFlow& f) {
        if (!ref.fx_jump.on() || !follows(f.scalar, ref.fx_jump.scalar)) return;
        if (f.ratio_fx == RatioFx::Daily && !f.per.empty()) {  // cada dia com o X dele
            for (auto& q : f.average)
                if (q.t > 0.0) q.weight *= A(q.t);
            return;
        }
        if (!f.per.empty()) {  // c não salta: só o X que converte
            const double a = A(f.average.empty() ? f.t_fix.value_or(f.t_pay) : f.average.back().t);
            if (f.ratio_fx != RatioFx::Fixed) f.amount *= a;
            if (f.ratio_fx == RatioFx::Inside) f.strike /= a;
            return;
        }
        const double a = A(f.t_fix.value_or(f.t_pay));
        if (!f.average.empty()) {
            for (auto& q : f.average) {
                if (q.t > 0.0) q.weight *= A(q.t);
                if (f.floating_strike) q.weight /= a;
            }
            if (f.floating_strike) f.amount *= a;
        } else if (f.t_reset || f.reset_fixing) {
            f.amount *= a / A(f.t_reset.value_or(0.0));
        } else {
            f.amount *= a;
            if (f.option) f.strike /= a;
        }
    };
    for (double& v : h.values) v *= 1.0 - t.extinguisher->recovery;
    GenericTrade o;
    o.id = t.id, o.csa = t.csa, o.extinguisher = t.extinguisher;
    o.extinguisher->hazard = h;  // já líquida da recovery
    split_periods(t, mkt_.numeraire, [&](GenericTrade x, const std::string&, double T, double) {
        const double q = std::exp(-h.integral(std::max(T, 0.0)));
        for (auto& f : x.flows) quanto(f), f.amount *= q, o.flows.push_back(std::move(f));
        for (auto& l : x.cdi) l.notional *= q, o.cdi.push_back(std::move(l));
        for (auto& l : x.floats) l.notional *= q * (l.scalar == ref.fx_jump.scalar && !l.scalar.empty() ? A(T) : 1.0), o.floats.push_back(std::move(l));
    });
    return o;
}

inline void GenericEngine::compile_worlds() {
    const std::size_t E = t_.size() - 1, N = sets_.size();
    for (std::size_t n = 0; n < N; ++n) {
        World& w = worlds_[n];
        const auto& refs = refs_[w.book];
        w.cva.assign(E, 1.0), w.other.assign(E, 1.0);
        for (std::size_t r = 0; r < refs.size(); ++r) {
            const StepCurve &hc = book_[w.book].hazard, &hr = refs[r].x.hazard, both = common_shock(hc, refs[r].x);
            const bool path = !refs[r].curve.empty();
            if (path) {
                const std::size_t c = mkt_.curve(refs[r].curve);
                typename World::Path p{proj_of(c), static_cast<std::uint32_t>(c), w.state[r] == 2, {}};
                for (std::size_t e = 0; e < E; ++e) p.common.push_back(both.integral(t_[e]));
                w.paths.push_back(std::move(p));
            }
            for (std::size_t e = 0; e < E; ++e) {
                const double q = path && w.state[r] == 2 ? 0.0 : path ? 1.0 : std::exp(both.integral(t_[e]) - hr.integral(t_[e])), dc = hc.integral(t_[e + 1]) - hc.integral(t_[e]);
                const double k = dc > 0.0 ? std::clamp((both.integral(t_[e + 1]) - both.integral(t_[e])) / dc, 0.0, 1.0) : 0.0;
                // sem mundo próprio, quebrar junto é o mesmo que já ter quebrado
                const double joint = q * k;
                w.cva[e] *= w.state[r] == 0 ? q - joint : w.state[r] == 1 ? joint : 1.0 - q + (refs[r].joint_world ? 0.0 : joint);
                w.other[e] *= w.state[r] == 0 ? q : w.state[r] == 1 ? 0.0 : 1.0 - q;
            }
        }
        for (std::size_t e = 0; e < E && !refs.empty(); ++e) {
            const std::size_t i = e * N + n;
            wt_.cva[i] *= w.cva[e];
            for (auto* v : {&wt_.dva, &wt_.rec, &wt_.post, &wt_.borrow, &wt_.lend}) (*v)[i] *= w.other[e];
        }
    }
}

}  // namespace qf::xa::gmc
