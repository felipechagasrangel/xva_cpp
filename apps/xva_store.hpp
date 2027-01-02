#pragma once
// Armazenamento diário em CSV: uma pasta por tabela e por data, um arquivo por carteira.
//
//   <raiz>/<tabela>/date=AAAA-MM-DD/<parte>.csv
//
// Cada máquina grava só os seus arquivos, então não há disputa. O arquivo aparece pronto (grava ao lado
// e renomeia). A tabela `runs` é gravada por último: se a parte está lá, as outras estão completas.
// Esquema das tabelas: docs/arquitetura/explain_diario.md

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <type_traits>

#include "qf/xasset/explain.hpp"
#include "qf/xasset/capital_view.hpp"
#include "qf/xasset/views.hpp"

namespace xva_store {

using namespace qf::xa::gmc;

class Table {
public:
    Table(const std::string& root, const std::string& table, const std::string& date, const std::string& part,
          const std::string& header)
        : path_(std::filesystem::path(root) / table / ("date=" + date) / (part + ".csv")), out_(header + "\n") {}
    template <class... A>
    void row(const A&... a) {
        std::size_t k = 0;
        ((out_ += k++ ? "," : "", cell(a)), ...);
        out_ += '\n';
    }
    void save() const {
        std::filesystem::create_directories(path_.parent_path());
        auto tmp = path_;
        tmp += ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary);
            f << out_;
            f.close();
            if (!f) throw std::runtime_error("nao consegui gravar " + tmp.string());
        }
        std::filesystem::rename(tmp, path_);
    }

private:
    template <class T>
    void cell(const T& v) {
        if constexpr (std::is_floating_point_v<T>) {
            if (!std::isfinite(v)) return;  // vazio = não se aplica
            char s[32];
            std::snprintf(s, sizeof s, "%.12g", static_cast<double>(v));
            out_ += s;
        } else if constexpr (std::is_integral_v<T>) {
            out_ += std::to_string(v);
        } else {
            const std::string s(v);
            if (s.find_first_of(",\"\r\n") != std::string::npos) throw std::invalid_argument("CSV: texto com separador: " + s);
            out_ += s;
        }
    }
    std::filesystem::path path_;
    std::string out_;
};

// Níveis do mercado do dia (o que é comum a todas as carteiras) e a variação contra D-1
inline void write_market(const std::string& root, const Snapshot& s, const std::vector<MoveRow>& moves) {
    Table m(root, "market", s.date, "mercado", "kind,factor,bucket,tenor,value");
    const auto cmd = dollar_commodities(s.market);  // commodity: grava o que é cotado, preço em US$ e curva futura
    for (std::size_t i = 0; i < s.market.curves.size(); ++i) {
        const auto& c = s.market.curves[i];
        const QuotedFactor q = quoted_curve(s.market, cmd, i);
        for (std::size_t j = 0; j < q.level.size(); ++j) m.row(q.kind, q.factor, j, static_cast<double>(j) / 12.0, q.level[j]);
        for (std::size_t k = 0; k < c.vol.size(); ++k)
            for (std::size_t j = 0; j < c.vol[k].size(); ++j) m.row("curve_vol", c.factor_name(k), j, static_cast<double>(j) / 12.0, c.vol[k][j]);
    }
    for (std::size_t i = 0; i < s.market.scalars.size(); ++i) {
        const QuotedFactor q = quoted_spot(s.market, cmd, i);
        m.row(q.kind, q.factor, 0, 0.0, q.level[0]), m.row("spot_vol", s.market.scalars[i].name, 0, 0.0, s.market.scalars[i].vol);
    }
    for (const auto& [asset, days] : s.fixings.values)  // o oficial do dia, para a auditoria
        if (const auto it = days.find(s.day); it != days.end()) m.row("fixing", asset, 0, 0.0, it->second);
    auto steps = [&](const char* kind, const std::string& f, const StepCurve& c) {
        for (std::size_t b = 0; b < c.values.size(); ++b) m.row(kind, f, b, b ? c.edges[b - 1] : 0.0, c.values[b]);
    };
    for (const auto& [r, h] : s.hazard) steps("hazard", r, h);
    steps("own_hazard", "own", s.own.hazard);
    steps("borrow", "funding", s.fund.borrow);
    steps("lend", "funding", s.fund.lend);
    steps("col_rec", "collateral", s.col_rec);
    steps("col_post", "collateral", s.col_post);
    m.save();
    Table t(root, "moves", s.date, "mercado", "netting_set,effect,kind,factor,bucket,tenor,previous,current,move");
    for (const auto& r : moves) t.row("", effect_name(r.effect), r.kind, r.factor, r.bucket, r.tenor, r.previous, r.current, r.move());
    t.save();
}

struct PositionRow {
    std::string set, trade, product;
    double notional = 0.0, maturity = 0.0;
};
struct SetViews {
    std::vector<FlowRow> flows;
    std::vector<ProfileRow> profile;
    std::vector<StressRow> stress;
    std::vector<JumpRow> jumps;
    CapitalRow capital;
};
// n dias úteis depois de `date`. Como as datas do demo, só pula fim de semana: no trabalho, use o calendário real
inline std::string pay_date(const std::string& date, int n) {
    using namespace std::chrono;
    sys_days t = year{std::stoi(date.substr(0, 4))} / std::stoi(date.substr(5, 2)) / std::stoi(date.substr(8, 2));
    t += days{n / 5 * 7};
    for (n %= 5; n > 0;) {
        t += days{1};
        const weekday w{t};
        if (w != Saturday && w != Sunday) --n;
    }
    const year_month_day q{t};
    char o[40];
    std::snprintf(o, sizeof o, "%04d-%02u-%02u", int(q.year()), unsigned(q.month()), unsigned(q.day()));
    return o;
}
struct BookResult {
    std::string id;
    const Book* book = nullptr;                          // vazio se a carteira acabou
    std::vector<const SetRun*> runs;                     // um por netting set de `book`
    std::vector<SetExplain> explain;                     // vazio no primeiro dia
    std::vector<std::pair<std::string, std::vector<MoveRow>>> credit;
    std::vector<PositionRow> positions;
    std::vector<SetViews> views;                         // um por netting set de `book`
    double seconds_official = 0.0, seconds_explain = 0.0;
};

inline void write_book(const std::string& root, const Snapshot& s, const std::string& previous_date, const BookResult& b,
                       const GenericConfig& cfg) {
    const std::string& d = s.date;
    Table me(root, "measures", d, b.id, "netting_set,measure,value,std_error");
    Table ns(root, "netting_sets", d, b.id, "netting_set,rating,lgd,cds_bp,mtm,n_trades,csa,threshold,mta,mpor_days");
    Table se(root, "sensitivities", d, b.id, "netting_set,kind,factor,bucket,tenor,cva,dva,fva,colva,mva");
    Table ex(root, "exposure", d, b.id, "netting_set,t,epe,ene,pfe");
    for (std::size_t n = 0; b.book && n < b.book->sets.size(); ++n) {
        const RatedSet& q = b.book->sets[n];
        const SetRun& r = *b.runs[n];
        const std::string& id = q.set.id;
        me.row(id, "cva", r.r.cva, r.r.cva_se), me.row(id, "dva", r.r.dva, r.r.dva_se);
        me.row(id, "fca", r.r.fca, std::nan("")), me.row(id, "fba", r.r.fba, std::nan(""));
        me.row(id, "fva", r.r.fva, r.r.fva_se), me.row(id, "colva", r.r.colva, r.r.colva_se);
        me.row(id, "mva", r.r.mva, std::nan(""));
        const StepCurve& h = s.hazard.at(q.rating);
        const qf::xa::Csa c = q.set.csa.value_or(qf::xa::Csa{});
        ns.row(id, q.rating, q.set.lgd, 1e4 * q.set.lgd * h.integral(5.0) / 5.0, r.engine.dump_path(0).mtm[0], q.set.trades.size(),
               q.set.csa ? 1 : 0, c.threshold_cpty, c.mta_cpty, q.set.csa ? c.mpor_days : 0);
        for (const auto& x : sensitivity_rows(r.engine, r.r))
            se.row(id, x.kind, x.factor, x.bucket, x.tenor, x.value[0], x.value[1], x.value[2], x.value[3], x.value[4]);
        const auto& p = r.r.sets[0];
        for (std::size_t e = 0; e < p.epe.size(); ++e) ex.row(id, r.r.t[e], p.epe[e], p.ene[e], p.pfe[e]);
    }
    me.save(), ns.save(), se.save(), ex.save();
    Table po(root, "positions", d, b.id, "netting_set,trade_id,product,notional,maturity");
    for (const auto& p : b.positions) po.row(p.set, p.trade, p.product, p.notional, p.maturity);
    po.save();
    Table cf(root, "cashflows", d, b.id, "netting_set,trade_id,item,indexer,days,pay_date,projected,pv,amort");
    Table pr(root, "xva_profile", d, b.id, "netting_set,t0,t1,cva,dva,fva,colva,mva");
    Table fp(root, "funding_profile", d, b.id, "netting_set,t0,t1,need,excess");
    Table st(root, "stress", d, b.id, "netting_set,scenario,mtm,cva,dva,fva,colva,mva");
    Table ju(root, "default_jumps", d, b.id, "netting_set,jump,cva,loss,official");
    Table ca(root, "capital", d, b.id, "netting_set,method,why,ead,k_ccr,k_cva,ccr,cva,cva_alone");
    Table li(root, "limits", d, b.id, "netting_set,pfe_limit");
    std::map<std::string, double> notional;
    for (const auto& p : b.positions) notional[p.trade] = p.notional;
    for (std::size_t n = 0; b.book && n < b.book->sets.size(); ++n) {
        const std::string& id = b.book->sets[n].set.id;
        std::map<std::string, std::size_t> last;  // sem perna CDI, o notional sai no último pagamento
        std::map<std::string, double> amort;
        const auto& flows = b.views[n].flows;
        for (std::size_t k = 0; k < flows.size(); ++k) {
            amort[flows[k].trade] += flows[k].amort;
            const auto it = last.try_emplace(flows[k].trade, k).first;
            if (flows[k].days >= flows[it->second].days) it->second = k;
        }
        for (std::size_t k = 0; k < flows.size(); ++k) {
            const auto& f = flows[k];
            const bool all = amort[f.trade] == 0.0 && last[f.trade] == k;
            cf.row(id, f.trade, k, f.indexer, f.days, pay_date(d, f.days), f.projected, f.pv, all ? notional.at(f.trade) : f.amort);
        }
        for (const auto& p : b.views[n].profile) pr.row(id, p.t0, p.t1, p.v[0], p.v[1], p.v[2], p.v[3], p.v[4]), fp.row(id, p.t0, p.t1, p.need, p.excess);
        for (const auto& x : b.views[n].stress) st.row(id, x.scenario, x.mtm, x.v[0], x.v[1], x.v[2], x.v[3], x.v[4]);
        for (const auto& x : b.views[n].jumps) ju.row(id, x.size, x.cva, x.loss, x.official ? 1 : 0);
        if (const CapitalRow& q = b.views[n].capital; !q.set.empty()) {
            std::string why = q.why;
            std::replace(why.begin(), why.end(), ',', ';');
            ca.row(id, q.method, why, q.ead, q.k_ccr, q.k_cva, q.ccr, q.cva, q.cva_alone);
        }
        if (const auto it = s.pfe_limit.find(id); it != s.pfe_limit.end()) li.row(id, it->second);
    }
    cf.save(), pr.save(), fp.save(), st.save(), ju.save(), ca.save(), li.save();
    std::size_t extra = 0;
    if (!previous_date.empty()) {
        Table xp(root, "explain", d, b.id, "netting_set,step,effect,factor,measure,actual,predicted,convexity");
        Table ev(root, "events", d, b.id, "netting_set,type,detail");
        Table fi(root, "explain_files", d, b.id, "netting_set,measure,standard_prev,market,pd,pos,standard,hedge_dv01,hedge_spot,hedge_vega,hedge_funding,theta");
        for (const auto& x : b.explain) {
            extra += x.runs;
            const DayFiles& f = x.files;
            for (std::size_t m = 0; m < kVaNames.size(); ++m)
                fi.row(x.id, kVaNames[m], f.standard_prev[m], f.market[m], f.pd[m], f.pos[m], f.standard[m], f.hedge_dv01[m], f.hedge_spot[m], f.hedge_vega[m], f.hedge_funding[m], f.theta[m]);
            for (std::size_t k = 0; k < x.rows.size(); ++k)
                for (std::size_t m = 0; m < kVaNames.size(); ++m) {
                    const auto& r = x.rows[k];
                    const double none = std::nan("");
                    const bool second = r.effect == Effect::Delta || r.effect == Effect::Vol;
                    xp.row(x.id, k, effect_name(r.effect), r.factor, kVaNames[m], r.actual[m],
                           r.hedgeable ? r.predicted[m] : none, second ? r.convexity[m] : none);
                }
            for (const auto& e : x.events) ev.row(x.id, e.type, e.detail);
        }
        xp.save(), ev.save(), fi.save();
        Table mv(root, "moves", d, b.id, "netting_set,effect,kind,factor,bucket,tenor,previous,current,move");
        for (const auto& [id, rows] : b.credit)
            for (const auto& r : rows) mv.row(id, effect_name(r.effect), r.kind, r.factor, r.bucket, r.tenor, r.previous, r.current, r.move());
        mv.save();
    }
    Table ru(root, "runs", d, b.id, "schema,previous_date,n_paths,seed,grid,pfe_quantile,mta_smooth,seconds_official,seconds_explain,explain_runs,va_vols,pfe_vols");
    ru.row(9, previous_date, cfg.n_paths, cfg.seed, qf::xa::gmc::grid_name(cfg.grid), cfg.pfe_quantile,
           cfg.mta_smooth, b.seconds_official, b.seconds_explain, extra, s.market.vol_source, s.pfe ? s.pfe->vol_source : s.market.vol_source);
    ru.save();
}

}  // namespace xva_store
