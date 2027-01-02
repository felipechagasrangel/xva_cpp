#pragma once
// O MOTOR: declaração da classe. Os corpos estão em engine_*.hpp, um arquivo por assunto.
// Inclua sempre qf/xasset/generic_mc.hpp, que traz tudo: só com este arquivo o programa não linka.
// A teoria (relógio, curva, adjunto híbrido, vega, medidas) está no alto de qf/xasset/generic_mc.hpp.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "aad/number.hpp"
#include "qf/xasset/gmc/engine_types.hpp"

namespace qf::xa::gmc {

class GenericEngine : private detail::EngineTypes {
public:
    GenericEngine(GenericMarket mkt, std::vector<GenericNettingSet> sets, FundingCurves fund, GenericConfig cfg);
    // ---- diagnóstico -----------------------------------------------------------
    const GenericMarket& market() const { return mkt_; }
    const GenericConfig& config() const { return cfg_; }
    const std::vector<GenericNettingSet>& netting_sets() const { return book_; }
    const FundingCurves& funding_curves() const { return fund_; }
    // As curvas desta rodada, para integrate(), cr01(), own_cr01(), ftp01() e col_spread01(). Com extinguisher, os perfis
    // também dependem do crédito: integrate() com outra hazard e cr01() ficam incompletos (sensitivity_rows refaz a conta)
    XvaCurves xva_curves() const;
    // Fronteira de exercício das americanas, por nó, no câmbio. Uma linha por fluxo, na ordem da carteira. A put se exerce abaixo
    // dela, a call, acima. Longe de tudo (1e300 ou 0): não vale exercer
    std::vector<std::vector<double>> exercise_boundaries() const;
    double compile_seconds() const { return compile_seconds_; }
    std::size_t n_nodes() const { return nodes_.size(); }
    const std::vector<int>& nodes() const { return nodes_; }  // datas da grade, em dias úteis
    std::size_t n_factors() const { return n_active_; }
    const std::vector<std::string>& factor_names() const { return factors_; }  // ativos primeiro
    const std::vector<double>& cholesky_factor() const { return L_; }
    double node_time(std::size_t i) const { return nodes_[i] / double(kDaysPerYear); }
    // Grupos de colateral com rounding > 0: a derivada pathwise não vê esses degraus
    std::vector<std::string> groups_with_rounding() const;
    // Grupos de colateral, na ordem de PathDump::margin
    struct GroupInfo {
        std::string name;
        std::size_t set;
        Csa csa;
    };
    std::vector<GroupInfo> collateral_groups() const;
    std::size_t ring_rows() const { return ring_; }  // linhas da janela circular do MPOR
    // Simulados, ou usados só pela margem inicial, que não cria fator sorteado
    bool curve_active(std::size_t c) const { return curve_on_[c] || margin_curve_[c]; }
    bool scalar_active(std::size_t x) const { return scalar_on_[x] || margin_scalar_[x]; }
    std::size_t active_buckets() const { return Mact_; }
    // Entradas com sensibilidade não trivial: baldes das curvas ativas até o horizonte e ativos
    std::size_t n_risk_factors() const;
    State state() const;
    VolState vols() const { return vols_of(mkt_); }
    static VolState vols_of(const GenericMarket& m);
    VolState zero_vols() const;
    // O mesmo motor com as vols em vol + eps * dir. A vol muda drift, quanto e K: recompila tudo.
    GenericEngine with_vols(const VolState& dir, double eps) const;
    // O mesmo motor com outro crédito ou outros trades
    GenericEngine with_sets(std::vector<GenericNettingSet> sets) const { return GenericEngine(mkt_, std::move(sets), fund_, cfg_); }
    State zero_state() const;
    // Estado do mercado simulado numa data, para inspeção e testes
    struct MarketView {
        const GenericEngine* eng;
        std::size_t node;
        double log_b;
        const std::vector<std::vector<double>>* f;
        const std::vector<double>* spot_hist;
        // P_c(t_node, T), T em dias
        double bond(std::size_t c, int day) const {
            const std::size_t b0 = eng->mkt_.base_of(c);
            auto fw = [&](std::size_t j) {
                return (*f)[b0][j] + (eng->mkt_.curves[c].derived() ? eng->mkt_.curves[c].spread[j] : 0.0);
            };
            double s = 0.0;
            for (int d = eng->nodes_[node]; d < day;) {
                const int j = d / kDaysPerBucket, e = std::min(day, (j + 1) * kDaysPerBucket);
                s += fw(static_cast<std::size_t>(j)) * (e - d) / double(kDaysPerYear);
                d = e;
            }
            return std::exp(-s);
        }
        double spot(std::size_t x) const { return (*spot_hist)[x * eng->nodes_.size() + node]; }
    };
    // Simula o cenário `s` e chama obs(MarketView) em cada data. Não precifica.
    void observe_scenario(std::size_t s, const std::function<void(const MarketView&)>& obs) const;
    // Um cenário isolado, bit a bit igual ao que run() calculou para ele.
    PathDump dump_path(std::size_t scenario) const;
    // `st`: estado inicial alternativo (bump). A compilação não depende de f0 nem de S0.
    GenericResult run(SensMode mode = SensMode::None, const State* st = nullptr) const;

private:
    // Memória de trabalho e acumuladores: engine_work.hpp. Fita: engine_tape.hpp
    template <class T>
    struct Work;
    struct VegaPath;
    struct PathAdjoint;
    struct Grad;
    struct Acc;
    struct TapeInputs;
    struct TapeRunner;

    // ---- engine_run.hpp ----
    // Construtor, run() e fechamento: lotes, threads e os perfis finais
    void pfe_alloc(GenericResult& r) const;
    State from_nodes(const std::vector<Vec>& G, const std::vector<Vec>& X, std::size_t m, const State& s0,
                     double scale) const;
    State from_tape(const std::vector<Vec>& adj, std::size_t m, const State& s0, double scale, VolState* vega) const;
    std::size_t n_grads() const { return cfg_.gradients_by_set ? book_.size() : 1; }
    std::size_t grad_of(std::size_t world) const { return cfg_.gradients_by_set ? worlds_[world].book : 0; }
    void gradients(const Grad& a, const State& s0, std::array<State*, 4> grads, std::array<VolState*, 4> vegas) const;
    void finish(GenericResult& r, const Acc& a, SensMode mode, const State& s0, std::size_t draws,
                std::vector<float>& pfe) const;

    // ---- engine_worlds.hpp ----
    // Extinguisher, CDS e salto do câmbio: um netting set por estado das referências
    static std::vector<double> merged_edges(const StepCurve& a, const StepCurve& b);
    static StepCurve common_shock(const StepCurve& client, const Extinguisher& x);
    static double jump_factor(const Reference& r, const StepCurve& common, char state, double t, double T);
    std::uint32_t phi_index(std::size_t n, const Role& role, const GenericTrade& t, std::size_t x, double T, std::optional<double> reset = {}, bool nobody = false);
    const Flow& at_node(const Flow& f, std::size_t i, Flow& tmp) const;
    const FloatFlow& at_node(const FloatFlow& f, std::size_t i, FloatFlow& tmp) const;
    bool follows(const std::string& scalar, const std::string& fx) const;
    bool touches(const GenericTrade& t, const std::string& scalar) const;
    void make_worlds();
    GenericTrade surviving(const GenericTrade& t, const Extinguisher& ref) const;
    void compile_worlds();

    // ---- engine_compile.hpp ----
    // Validação, grade de datas, grupos de colateral, fatores e pesos das medidas
    void validate_market();
    void validate_credit();
    static int to_day(double t, const std::string& what);
public:
    static int last_day(const GenericTrade& t);           // dia útil do último pagamento
    static int horizon(const GenericNettingSet& s);       // fim da grade do netting set, se ele rodasse sozinho: um fim de mês
private:
    void compile_dates_and_groups();
    void compile_factors();
    std::uint32_t proj_of(std::size_t c);
    double step_sigma(std::size_t x, std::size_t i) const { return sg_[sig_begin_[x] + seg_at_[x * nodes_.size() + i]]; }
    std::vector<double> own_correlation(std::size_t c) const;
    std::uint32_t node_for(double t, const std::string& id) const;
    void compile_weights();

    // ---- engine_compile_trades.hpp ----
    // Dos trades do usuário aos fluxos internos: CDI, flutuantes e o resto
    template <class Fixed, class Log>
    void compile_cdi(const GenericCdiLeg& l, const std::string& id, std::vector<CdiLeg>& legs, Fixed&& fixed,
                     Log&& log) const;
    template <class Want, class SlotOf>
    void compile_float(const GenericFloatLeg& l, const std::string& id, std::vector<FloatFlow>& out, Want&& want, SlotOf&& slot);
    void compile_trades();
    void compile_calls();
    bool every_date(const Csa& c) const { return cfg_.grid == GridKind::Monthly || c.margin_frequency_days <= grid_step(cfg_.grid); }  // chama em toda data da grade?

    // ---- engine_vol.hpp ----
    // Variâncias, drift e convexidade, cada uma com o seu reverso (vega)
    template <class F>
    void vol_pieces(std::size_t x, int d0, int d1, F&& f) const;
    double variance(std::size_t x, int d0, int d1) const;
    double price_variance(std::size_t x, int d0, int d1) const;
    bool flat_price_vol(std::size_t x) const { return price_var_.empty() ? wvar_[x].empty() : price_var_[x].sum.empty(); }
    template <class T>
    T variance(const std::vector<T>& sigma, std::size_t x, int d0, int d1) const;
    std::size_t mu_steps(std::size_t c) const;
    std::size_t mu_offset(std::size_t c, std::size_t i) const;
    template <class T>
    std::vector<T> drift_of(std::size_t c, const VolSet<T>& vs) const;
    void drift_adjoint(std::size_t c, const Vec* bmu, std::vector<Vec>& bvol, std::vector<Vec>& bsig) const;
    std::vector<RatePoint> rate_points(const Caplet& q) const;
    template <class T>
    std::vector<T> rate_variance(const GenericMarket& mkt, const Caplet& q, const std::vector<std::vector<T>>& vol) const;
    void rate_variance_adjoint(const Caplet& q, const Vec* bv, std::vector<Vec>& bvol) const;
    ConvexityFactors convexity_factors(const GenericMarket& mkt, const std::vector<LogTerm>& terms) const;
    template <class T>
    static std::vector<std::vector<T>> cumulate(std::vector<std::vector<T>> S);
    template <class T>
    std::vector<T> log_convexity(const GenericMarket& mkt, const std::vector<LogTerm>& terms, const VolSet<T>& vs) const;
    void convexity_adjoint(const LogFlow& l, const Vec* bK, std::vector<Vec>& bvol, std::vector<Vec>& bsig) const;
    template <class T>
    std::vector<T> forward_variance(const GenericMarket& mkt, std::uint32_t x, std::uint32_t end, const VolSet<T>& vs) const;
    void forward_variance_adjoint(const ForwardVar& q, const Vec* bv, std::vector<Vec>& bvol, std::vector<Vec>& bsig) const;

    // ---- engine_fixings.hpp ----
    // O que os juros somam às opções com vários fixings, e o atraso do fixing (RateCov)
    CovSetup cov_setup(const GenericMarket& mkt, const RateCov& q) const;
    template <class Put>
    void cov_loads(const GenericMarket& mkt, const CovSetup& s, std::size_t m, int d, Put&& put) const;
    double cov_sign(const CovSetup& s, std::size_t profile, std::size_t f) const;
    double cov_scale(const CovSetup& s, std::size_t ch) const { return 1.0 / double(s.form[ch].size()); }
    template <class T>
    T cov_sigma(const GenericMarket& mkt, const VolSet<T>& vs, std::size_t x, std::size_t m) const;
    template <class T>
    std::vector<T> rate_cov(const GenericMarket& mkt, const RateCov& q, const VolSet<T>& vs) const;
    void rate_cov_adjoint(const RateCov& q, const Vec* bar, std::vector<Vec>& bvol, std::vector<Vec>& bsig) const;
    std::uint32_t cov_for(FlowKind kind, std::vector<std::uint32_t> assets, std::vector<int> day, std::vector<double> w, int last);
    template <class Fixes>
    std::uint32_t cov_of(FlowKind kind, std::vector<std::uint32_t> assets, const Fixes& fix, int last);
    template <class Fixes>
    std::uint32_t lag_of(std::uint32_t x, const Fixes& fix, std::optional<int> strike, int pay);
    template <class T>
    T lag_factor(const Work<T>& w, std::uint32_t id, std::size_t i, std::size_t j) const;

    // ---- engine_simulation.hpp ----
    // Sorteio, choques, avanço das curvas e fatores de desconto. T = double ou aad::Number: só a soma do incremento vai para a fita
    template <class T>
    void draw(Work<T>& w, std::size_t scenario) const;
    void stable_normals(std::size_t path, std::vector<double>& z) const;
    void start(Work<double>& w, const State& s) const;
    template <class T>
    void reset(Work<T>& w) const;
    template <class T>
    T short_rate(const Work<T>& w, std::size_t c, std::size_t b) const;
    template <class T>
    void shocks(Work<T>& w, std::size_t i) const;
    template <class T>
    void increments(Work<T>& w, std::size_t c, std::size_t i, std::size_t n, double dt) const;
    template <class T>
    void advance(Work<T>& w, std::size_t i) const;
    template <class T>
    void discount_factors(Work<T>& w, std::size_t i) const;

    // ---- engine_price.hpp ----
    // O kernel de preço V_k(t_i) e o adjunto dele escrito à mão (scatter)
    template <class T>
    T forward_of(const Work<T>& w, const Flow& f, std::size_t i) const;
    template <class T>
    T log_value(const Work<T>& w, const Flow& f, std::size_t i) const;
    template <class T>
    T log_exponent(const Work<T>& w, std::uint32_t at, std::size_t i) const;
    static double minus_one(double x) { return std::expm1(x); }
    static aad::Number minus_one(const aad::Number& x) { return aad::exp(x) - 1.0; }
    template <class T>
    T log_growth(const Work<T>& w, std::uint32_t j, std::size_t i) const;
    template <class T>
    T caplet_value(const Work<T>& w, const FloatFlow& f, std::uint32_t j, std::size_t i) const;
    template <class T>
    T price(Work<T>& w, std::size_t k, std::size_t i) const;
    void scatter(Work<double>& w, std::size_t k, std::size_t i, const Vec& wt, Grad& A, VegaPath* vp = nullptr) const;
    bool needed(std::size_t k, std::size_t i) const;

    // ---- engine_asian.hpp ----
    // Média: compilação, preço e reverso
    template <class Want, class SlotOf>
    typename AsianFlow::Fix locate_fixing(AsianFlow& a, const ScalarRiskFactors& sc, int d, double weight, Want&& want, SlotOf&& slot);
    template <class Want, class SlotOf>
    void compile_average(const GenericFlow& f, const std::string& id, Flow& o, Want&& want, SlotOf&& slot, bool store);
    template <class T>
    SpanLine<T> span_line(const Work<T>& w, const Flow& f, const typename AsianFlow::Span& s, std::size_t i, const T& lnS) const;
    double growth_at(const AsianFlow& a, std::size_t x, int now, int day) const;
    double rate_growth(const Flow& f, std::size_t i, std::size_t j, std::size_t ch, double g) const;
    template <class T, class Var>
    T asian_value(Work<T>& w, const Flow& f, std::size_t i, Var&& var_of, const std::vector<std::decay_t<decltype(std::declval<Var>()(0, 1))>>* rates) const;
    template <class DlnP, class DlnS, class Dvol, class Dcov, class Dlag>
    void scatter_asian(Work<double>& w, const Flow& f, std::size_t i, DlnP&& dlnP, DlnS&& dlnS, Dvol&& dvol, Dcov&& dcov, Dlag&& dlag) const;

    // ---- engine_commodity.hpp ----
    // Razão de dois ativos e PTAX diária: compilação, preço e reverso
    template <class Want, class SlotOf>
    void compile_daily(const GenericFlow& f, const std::string& id, Flow& o, Want&& want, SlotOf&& slot, bool store);
    template <class T>
    DailyVar<T> daily_var(const DailyFlow& d, const GenericMarket& m, const std::vector<std::vector<T>>& sigma, const std::vector<std::vector<T>>& simulated, const std::vector<T>* rates) const;
    std::size_t ratio_per(const GenericFlow& f) const { return mkt_.scalar(f.per); }
    template <class AddLog>
    double compile_ratio(const GenericFlow& f, const std::string& id, Flow& o, AddLog&& add_log, bool store);
    template <class F>
    static void joint_pieces(const GenericMarket& m, std::size_t x, std::size_t y, int d0, int d1, F&& f);
    template <class T>
    RatioVar<T> ratio_var(const RatioFlow& r, const GenericMarket& m, const std::vector<std::vector<T>>& sigma, const std::vector<std::vector<T>>& simulated, const std::vector<T>* rates) const;
    double bridge_time(const RatioFlow::Fix& q) const { return (nodes_[q.b] - nodes_[q.a]) / double(kDaysPerYear) * q.u * (1.0 - q.u); }
    template <class T>
    T ratio_past(const Work<T>& w, const RatioFlow& r, const RatioVar<T>& v, std::size_t j) const;
    template <class T>
    T ratio_value(Work<T>& w, const Flow& f, std::size_t i, const RatioVar<T>& v, RatioGrad* g = nullptr) const;
    template <class LogScatter, class DlnP, class DlnS, class Dvol, class Dcov>
    void scatter_ratio(Work<double>& w, const Flow& f, std::size_t i, bool vega, LogScatter&& dlog, DlnP&& dlnP, DlnS&& dlnS, Dvol&& dvol, Dcov&& dcov) const;
    template <class T>
    T daily_past(const Work<T>& w, std::uint32_t x, const AsianFlow::Fix& q, const T& bridge) const;
    template <class T>
    T daily_value(Work<T>& w, const Flow& f, std::size_t i, const DailyVar<T>& v, DailyGrad* g = nullptr) const;
    template <class DlnP, class DlnS, class Dvol, class Dcov, class Dlag>
    void scatter_daily(Work<double>& w, const Flow& f, std::size_t i, bool vega, DlnP&& dlnP, DlnS&& dlnS, Dvol&& dvol, Dcov&& dcov, Dlag&& dlag) const;

    // ---- engine_path_options.hpp ----
    // Barreira, lookback e americana: preço e reverso
    template <class T>
    T no_touch_step(const Work<T>& w, const BarrierState& q, std::size_t i, double* grad = nullptr) const;
    template <class T>
    T barrier_value(const Work<T>& w, const Flow& f, std::size_t i, const T& P, const T& F, const T& v, const T& sigma, const T& spot) const;
    template <class T>
    T peak_step(const Work<T>& w, const LookbackState& q, std::size_t i, double* grad = nullptr) const;
    template <class T>
    T peak_of(const Work<T>& w, const Flow& f, std::size_t i) const;
    int peak_wins(double lnM, double lnS, const Flow& f, const LookbackState& q) const;
    template <class T>
    T lookback_value(const Work<T>& w, const Flow& f, std::size_t i, const T& P, const T& F, const T& v, const T& sigma) const;
    template <class T>
    T lookback_known(const Work<T>& w, const Flow& f) const;
    template <class T, class Rate, class Var>
    std::vector<T> exercise_edges(Rate&& rate, Var&& var) const;
    std::vector<double> exercise_edges(const State& s) const;
    void compile_exercise();
    void exercise_adjoint(const State& s, const std::vector<Vec>& bedge, std::vector<Vec>& G, std::vector<Vec>* bsig) const;
    double price_sigma(std::size_t x, std::size_t i) const;
    template <class DlnP, class DlnS, class Dlag, class Dsig, class Dvar>
    void scatter_lookback(Work<double>& w, const Flow& f, std::size_t i, DlnP&& dlnP, DlnS&& dlnS, Dlag&& dlag, Dsig&& dsig, Dvar&& dvar) const;
    template <class DlnP, class DlnS, class Dlag, class Dsig, class Dvar, class Dedge>
    void scatter_barrier(Work<double>& w, const Flow& f, std::size_t i, DlnP&& dlnP, DlnS&& dlnS, Dlag&& dlag, Dsig&& dsig, Dvar&& dvar, Dedge&& dedge) const;

    // ---- engine_exposure.hpp ----
    // Passada 1: simula, precifica, chama margem e acumula exposição
    template <class T>
    static T required(const Csa& c, const T& v);
    static double required_slope(const Csa& c, double v);
    bool from_csa() const { return cfg_.funding_collateral == FundingCollateral::FromCsa; }
    std::size_t fund_set(std::size_t ns) const { return cfg_.funding == FundingScope::Portfolio ? 0 : ns; }
    double fund_slope(const Group& g, double held) const;
    template <class T>
    T path_weight(const Work<T>& w, std::size_t n, std::size_t e, std::size_t i, std::array<double, 3>* grad = nullptr) const;
    template <class T>
    std::array<T, kMeasures> forward_t(Work<T>& w, std::size_t scenario, Acc* acc, PathAdjoint* pa, PathDump* dump,
                                       float* pfe) const;
    Vec forward(Work<double>& w, std::size_t scenario, Acc* acc, PathAdjoint* pa, PathDump* dump,
                                      float* pfe = nullptr) const;
    template <class T>
    void margin_call(Work<T>& w, std::size_t g, std::size_t e, PathAdjoint* pa, bool boundary) const;
    template <class T>
    void record_margin(const Work<T>& w, std::size_t g, std::size_t e, MarginCall& m) const;
    static void store_margin(PathAdjoint* pa, std::size_t i, double slope, double carry);
    bool boundary_on() const { return cfg_.mta_smooth > 0.0 && cfg_.mta_method == MtaMethod::Boundary; }
    template <class T>
    Replay replay(const Work<T>& w, std::size_t g, double level) const;
    template <class T>
    void boundary_terms(const Work<T>& w, PathAdjoint* pa, std::array<T, kMeasures>& xva) const;

    // ---- engine_adjoint.hpp ----
    // Passada 2 do híbrido: o mesmo caminho, com o peso de cada V_k(t_i)
    bool scatter_date(Work<double>& w, PathAdjoint& pa, std::size_t i, Acc& A) const;
    void scatter_path(Work<double>& w, PathAdjoint& pa, Acc& A) const;
    void scatter_path_back(Work<double>& w, PathAdjoint& pa, Acc& A) const;
    void bonds_to_buckets(VegaPath& p, std::size_t i) const;

    // ---- dados ----
    GenericMarket mkt_;
    std::vector<GenericNettingSet> book_;         // como o usuário deu
    std::vector<GenericNettingSet> sets_;         // um por mundo; sem extinguisher, igual a book_
    std::vector<World> worlds_;                   // [mundo]
    std::vector<std::vector<Role>> roles_;        // [mundo][trade]
    std::vector<std::vector<Reference>> refs_;    // [netting set]
    std::vector<double> alive_, phi_;
    std::map<std::vector<double>, std::uint32_t> phi_at_;
    FundingCurves fund_;
    GenericConfig cfg_;
    double compile_seconds_ = 0.0;
    // grade
    std::vector<int> nodes_;                   // dia de cada nó
    std::vector<std::uint32_t> node_of_day_, expo_, expo_of_node_;
    std::vector<double> t_;                    // datas de exposição + fim
    std::size_t Mact_ = 0, ring_ = 1;
    std::vector<std::uint32_t> pfe_node_, pfe_row_;  // datas do PFE: linha -> nó, e nó -> linha (kNone: não é data de PFE)
    // fatores
    std::size_t num_ = 0, n_active_ = 0, n_draw_ = 0;
    std::vector<bool> curve_on_, scalar_on_;
    std::vector<bool> margin_curve_, margin_scalar_;  // usados pela margem inicial
    std::vector<std::size_t> fac_curve_, fac_scalar_, dom_, for_;  // dom_ e for_: curvas do drift de cada ativo
    std::vector<std::string> factors_;
    std::vector<double> L_;
    std::vector<double> Lall_;           // só com stable_draws: Cholesky de todos os fatores do mercado
    std::vector<std::size_t> in_all_;    // posição de cada fator em Lall_
    std::size_t n_all_ = 0;
    std::vector<std::vector<double>> mu_;
    std::vector<std::size_t> vol_begin_;  // posição das vols de cada curva em Acc::vol
    std::size_t n_vol_ = 0, n_conv_ = 0;
    std::vector<double> sg_;                        // vol de cada faixa, os ativos em sequência
    std::vector<int> seg_end_;                      // dia em que cada faixa acaba
    std::vector<std::size_t> sig_begin_, mu_begin_; // posição de cada ativo em sg_ e de cada curva em Acc::mu
    std::vector<std::uint32_t> seg_at_;             // [ativo][nó]: faixa do passo que começa no nó
    std::vector<PriceVar> price_var_;               // [ativo], só com GenericMarket::pricing
    std::vector<std::vector<double>> wvar_;         // [ativo][dia]: variância acumulada (vazio: vol constante)
    std::size_t n_mu_ = 0;
    // trades
    std::vector<Flow> flows_;
    std::vector<AsianFlow> asians_;
    std::vector<DailyFlow> dailies_;
    std::vector<DailyVar<double>> daily_var_;
    std::vector<DailyVar<aad::Number>> daily_const_;
    std::vector<RatioFlow> ratios_;
    std::vector<RatioVar<double>> ratio_var_;
    std::vector<RatioVar<aad::Number>> ratio_const_;  // as mesmas, para a fita sem vega
    std::vector<CdiLeg> legs_;
    std::vector<FloatFlow> floats_;
    std::vector<Caplet> caplets_;
    std::vector<ForwardVar> forwards_;
    std::vector<BarrierState> barriers_;
    std::vector<double> edge_;  // exercise_edges() do estado inicial
    std::vector<LookbackState> lookbacks_;
    std::vector<RateCov> covs_;
    std::map<std::tuple<int, std::vector<std::uint32_t>, std::vector<int>, std::vector<double>, int>, std::uint32_t> cov_id_;
    std::vector<std::vector<std::uint32_t>> fixing_at_;  // por nó: FloatFlows Term que fixam nele
    std::vector<std::size_t> proj_;                      // curvas com conta própria (pernas 1D)
    std::vector<LogFlow> logs_;
    std::vector<TradeC> trades_;
    std::vector<Slot> slots_;
    std::vector<std::size_t> slot_begin_;
    std::vector<std::uint32_t> ns_begin_, trade_group_;
    std::vector<Group> groups_;
    // pesos das medidas por data
    std::size_t n_fund_ = 1;
    XvaWeights wt_;
};

}  // namespace qf::xa::gmc
