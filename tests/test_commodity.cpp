// Commodity em dolar liquidada em reais: commodity.hpp
#include <cstdio>
#include <filesystem>
#include <functional>

#include "qf/xasset/commodity.hpp"
#include "qf/xasset/explain_sample.hpp"
#include "qf/xasset/quote.hpp"

using namespace qf::xa::gmc;

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "[ OK  ]" : "[FALHOU]", what.c_str());
    if (!ok) ++g_failures;
}
static std::string fmt(const char* f, double a, double b = 0.0, double c = 0.0) {
    char s[256];
    std::snprintf(s, sizeof s, f, a, b, c);
    return s;
}
static bool throws(const std::function<void()>& f, const char* part) {
    try { f(); } catch (const std::exception& e) { return std::string(e.what()).find(part) != std::string::npos; }
    return false;
}
static const std::string FX = "USDBRL", OIL = "BRENTBRL";
static double black(double F, double K, double sd) {
    const double d = std::log(F / K) / sd + 0.5 * sd;
    return F * aad::normal_cdf(d) - K * aad::normal_cdf(d - sd);
}
static GenericNettingSet one(std::vector<GenericTrade> t) {
    GenericNettingSet n;
    n.id = "N", n.trades = std::move(t), n.hazard = StepCurve{{1, 2}, {0.03, 0.05, 0.06}};
    return n;
}

int main(int argc, char** argv) try {
    const std::string data = argc > 1 ? argv[1] : "data";
    const sample::DailyBooks w({3}, 11);
    Snapshot s = w.now();
    const GenericMarket base = s.market;
    const NewCommodity oil{"BRENT", "Brent", "barril", 80.0, 0.34, {{0.25, 79}, {0.5, 78}, {1, 76}, {2, 73}, {3, 71}}, {{FX, -0.30}}};
    const GenericMarket m = add_commodity(base, oil);
    const std::size_t C = m.scalar(OIL), X = m.scalar(FX), Y = m.curve("BRENT");
    const double x0 = m.scalars[X].S0, sx = m.scalars[X].vol;
    GenericConfig cfg = sample::daily_config(400);
    auto mtm = [&](const GenericMarket& k, const GenericTrade& t) { return GenericEngine(k, {one({t})}, {}, cfg).dump_path(0).mtm[0]; };
    auto fx_fwd = [&](double T) { return x0 * std::exp((zero_rate(m, "DI", T) - zero_rate(m, "USD", T)) * T); };
    {
        double worst = 0.0;
        for (const auto& q : oil.futures) worst = std::max(worst, std::fabs(future_usd(m, OIL, q.years) / q.price - 1.0));
        check(worst < 1e-12, "a curva futura em US$ volta exata nos prazos cotados");
        const double T = 1.5, F = future_usd(m, OIL, T), G = fx_fwd(T), q = 1e4;
        const auto avg = daily_average(T, 42);
        double mean_brl = 0.0, up = 0.0, dn = 0.0;
        for (const auto& a : avg) mean_brl += a.weight * future_usd(m, OIL, a.t) * fx_fwd(a.t), up += a.weight * future_usd(m, OIL, a.t) * fx_fwd(a.t), dn += a.weight * fx_fwd(a.t);
        double lag = 0.0;
        auto zero = [&](double K, bool usd, bool asian) {  // o termo puro; com o atraso do fixing, uma fracao de bp
            const auto t = commodity_forward("t", "DI", OIL, FX, K, usd, T, asian ? avg : std::vector<AverageFixing>{}, T + 2.0 / 252, q);
            GenericConfig pure = cfg;
            pure.fixing_lag = false;
            const double v = GenericEngine(m, {one({t})}, {}, pure).dump_path(0).mtm[0];
            lag = std::max(lag, std::fabs(mtm(m, t) - v) / (q * F * G));
            return std::fabs(v) / (q * F * G);
        };
        check(zero(F * G, false, false) < 1e-10 && zero(F, true, false) < 1e-10, fmt("termo ao par: strike em R$ = futuro x dolar a termo (%.2f); em US$ = o futuro (%.2f)", F * G, F));
        check(zero(mean_brl, false, true) < 1e-10 && zero(up / dn, true, true) < 1e-10, fmt("NDF asiatico ao par: media dos termos em R$ (%.2f); em US$, media ponderada pelo dolar (%.4f)", mean_brl, up / dn));
        check(lag > 0.0 && lag < 1e-4, fmt("o atraso de 2 dias e o da media de 2 meses pesam ate %.2f bp", 1e4 * lag));
        check(zero(F * G, false, true) > 1e-4, "a media tem preco diferente do fixing unico");
    }
    {  // com a vol dos juros em zero, a EPE tem formula: em R$, Black com a vol composta; em US$, Black com a vol da commodity em dolar
        GenericMarket z = m;
        for (auto& c : z.curves) for (auto& r : c.vol) for (double& v : r) v = 0.0;
        GenericConfig q = cfg;
        q.n_paths = 40000, q.pfe = false;
        const double T = 2.0, F = future_usd(m, OIL, T), G = fx_fwd(T), K = 1.05 * F, sc = oil.vol, sC = std::sqrt(sc * sc + sx * sx - 0.6 * sc * sx), P = std::exp(-zero_rate(m, "DI", T) * T);
        double worst[2] = {0.0, 0.0}, drift = 0.0;
        for (int usd = 0; usd < 2; ++usd) {
            const auto r = GenericEngine(z, {one({commodity_forward("t", "DI", OIL, FX, usd ? K : K * G, usd, T, {}, T, 1e4)})}, {}, q).run();
            for (std::size_t e = 1; e + 1 < r.t.size(); ++e) {
                const double t = r.t[e];
                if (t < 0.25 || t > 1.95 || std::fabs(12 * t - std::round(12 * t)) > 1e-9) continue;
                const double want = 1e4 * P * (usd ? G * black(F, K, sc * std::sqrt(t)) : black(F * G, K * G, sC * std::sqrt(t)));
                worst[usd] = std::max(worst[usd], std::fabs(r.sets[0].epe[e] / want - 1.0));
                drift = std::max(drift, std::fabs(r.sets[0].epe[e] - r.sets[0].ene[e] - 1e4 * P * G * (F - K)) / (1e4 * P * G * F));
            }
        }
        check(worst[0] < 0.03 && worst[1] < 0.03 && drift < 0.01, fmt("EPE = Black: strike em R$ com a vol composta (%.1f%%), em US$ com a vol da commodity (%.1f%%); martingal (%.2f%%)", 100 * worst[0], 100 * worst[1], 100 * drift));
    }
    {  // o dolar salta no default: a commodity em reais salta junto
        const double J = 0.25, T = 2.0;
        GenericConfig q = cfg;
        q.pfe = false;
        auto n = one({commodity_forward("t", "DI", OIL, FX, future_usd(m, OIL, T), true, T, {}, T, 1e4)});
        const auto a = GenericEngine(m, {n}, {}, q).run();
        n.fx_jump = {FX, J};
        const auto b = GenericEngine(m, {n}, {}, q).run();
        double want = 0.0;  // todo o valor e proporcional ao dolar: a EPE escala com (1+J) exp(-J H)
        for (std::size_t e = 0; e + 1 < a.t.size(); ++e) want += n.lgd * (1.0 + J) * std::exp(-J * n.hazard.integral(a.t[e])) * a.sets[0].epe[e] * (std::exp(-n.hazard.integral(a.t[e])) - std::exp(-n.hazard.integral(a.t[e + 1])));
        GenericMarket stuck = m;
        stuck.scalars[C].jumps_with.clear();
        const double wrong = GenericEngine(stuck, {n}, {}, q).run().cva;
        check(std::fabs(b.cva / want - 1.0) < 2e-3 && std::fabs(wrong / want - 1.0) > 0.1, fmt("dolar +25%% no default: CVA %.0f = formula (%.0f). Se a commodity ficasse parada: %.0f", b.cva, want, wrong));
    }
    for (const bool margin : {false, true}) {  // sensibilidades
        const auto avg = daily_average(1.4, 30);
        auto n = one({commodity_forward("a", "DI", OIL, FX, 400, false, 2.0, {}, 2.0, 5e3), commodity_forward("b", "DI", OIL, FX, 74, true, 1.4, avg, 1.5, -8e3), option_on("c", "DI", OIL, 420, 1.5, 4e3, true),
                      asian_option_on("d", "DI", OIL, 430, avg, 1.5, -3e3, false)});
        n.fx_jump = {FX, 0.2};
        if (margin) n.csa = sample::csa(sample::CsaKind::Threshold, 0.0);
        GenericConfig q = cfg;
        q.n_paths = 64, q.pfe = false, q.vega = true;
        const GenericEngine e(m, {n}, {}, q);
        const auto h = e.run(SensMode::Hybrid), f = e.run(SensMode::FullTape);
        State hi = e.state(), lo = hi;
        hi.scalar[C] *= 1 + 1e-6, lo.scalar[C] *= 1 - 1e-6;
        const double g = f.dcva.scalar[C], bump = (e.run(SensMode::None, &hi).cva - e.run(SensMode::None, &lo).cva) / (2e-6 * m.scalars[C].S0);
        double d = 0.0;
        for (std::size_t x : {C, X}) d = std::max({d, std::fabs(h.dcva.scalar[x] / f.dcva.scalar[x] - 1.0), std::fabs(h.vcva.scalar[x] / f.vcva.scalar[x] - 1.0)});
        for (std::size_t j = 0; j < 24; ++j) d = std::max(d, std::fabs(h.dcva.curve[Y][j] - f.dcva.curve[Y][j]) / (1.0 + std::fabs(f.dcva.curve[Y][j])));
        check(d < 1e-9 && std::fabs(bump / g - 1.0) < 1e-5, std::string(margin ? "com" : "sem") + fmt(" CSA: deltas e vegas do hibrido = fita (%.0e) = bump (%.0e)", d, std::fabs(bump / g - 1.0)));
    }
    {
        const auto t = forward_on("u", "DI", FX, 5.6, 1.5, 1.5, 1e6);
        const auto a = GenericEngine(base, {one({t})}, {}, cfg).run(), b = GenericEngine(m, {one({t})}, {}, cfg).run();
        check(a.cva == b.cva && a.sets[0].epe == b.sets[0].epe, "ter commodity no mercado nao muda um NDF de dolar");
        Snapshot k = s;
        k.market = m;
        Shock fx, cm;
        fx.fx_pct = 10, cm.commodity_pct = 10;
        const auto u = shocked(k, fx).market, v = shocked(k, cm).market;
        check(std::fabs(future_usd(u, OIL, 1.0) - 76) < 1e-9 && std::fabs(future_usd(v, OIL, 1.0) - 83.6) < 1e-9 && v.scalars[X].S0 == x0 && std::fabs(u.scalars[C].S0 / m.scalars[C].S0 - 1.1) < 1e-12, "choque do dolar: o preco em US$ nao muda, o em reais sobe. Choque da commodity: o dolar nao muda");
    }
    {  // correlacoes: o que foi pedido em US$ volta da matriz em reais
        NewCommodity soy{"SOJA", "Soja", "bushel", 10.0, 0.20, {{1, 10.3}}, {{FX, -0.20}, {"BRENT", 0.25}, {"DI#0", 0.10}}};
        const GenericMarket b = add_commodity(m, soy);
        const auto& S = b.scalars[b.scalar("SOJABRL")];
        const double vo = b.scalars[C].vol, vs = S.vol;
        auto cov = [&](const std::string& p, const std::string& q, double a, double c) { return b.corr.rho(p, q) * a * c; };
        const double both = cov(OIL, "SOJABRL", vo, vs) - cov(OIL, FX, vo, sx) - cov(FX, "SOJABRL", sx, vs) + sx * sx;
        const double di = (cov("SOJABRL", "DI#0", vs, 1.0) - cov(FX, "DI#0", sx, 1.0)) / 0.20, usd = (cov("SOJABRL", FX, vs, sx) - sx * sx) / (0.20 * sx);
        check(std::fabs(both / (0.34 * 0.20) - 0.25) < 1e-12 && std::fabs(di - 0.10) < 1e-12 && std::fabs(usd + 0.20) < 1e-12, "correlacoes em US$ (outra commodity, juros e dolar) recuperadas da matriz em reais");
        GenericMarket term = base;
        set_vol_term(term.scalars[X], {0.5, 1.0}, {0.22, 0.17, 0.14});
        term = add_commodity(term, oil);
        const auto &o = term.scalars[C], &x = term.scalars[X];
        double worst = 0.0;
        for (std::size_t k = 0; k < 3; ++k) worst = std::max(worst, std::fabs(o.sigma(k) - std::sqrt(0.34 * 0.34 + x.sigma(k) * x.sigma(k) - 0.6 * 0.34 * x.sigma(k))));
        check(worst < 1e-12 && o.vol_shape.edges == x.vol_shape.edges, "vol do dolar por prazo: a vol em reais acompanha cada faixa");
    }
    {  // arquivo
        const GenericMarket a = add_commodities(base, data + "/commodities_ilustrativo.csv"), h = add_commodities(base, data + "/commodities_ilustrativo.csv", true);
        check(a.commodities.size() == 3 && a.commodities.at(OIL).unit == "barril" && a.commodities.at(OIL).last_quote == 3.0 && h.scalars[h.scalar(OIL)].vol > a.scalars[a.scalar(OIL)].vol &&
                  h.scalars[h.scalar("SOJABRL")].vol == a.scalars[a.scalar("SOJABRL")].vol && a.scalars[a.scalar(OIL)].S0 == m.scalars[C].S0, "arquivo de exemplo: tres commodities; vol_hist so no mercado do PFE");
        const auto tmp = std::filesystem::temp_directory_path() / ("qf_cmd_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".csv");
        auto load = [&](const std::string& body) { std::ofstream(tmp) << "commodity,item,chave,valor\n" << body; (void)add_commodities(base, tmp.string()); };
        const std::string ok = "AB,spot_usd,,10\nAB,future,1,11\nAB,vol,,0.2\nAB,corr,USDBRL,0\n";
        load(ok);
        const bool bad = throws([&] { load("AB,spot_usd,,10\nAB,vol,,0.2\nAB,corr,USDBRL,0\n"); }, "future") && throws([&] { load("AB,spot_usd,,10\nAB,future,1,11\nAB,vol,,0.2\n"); }, "correlacao com o USDBRL") &&
                         throws([&] { load(ok + "AB,corr,DI#0,1.2\n"); }, "correlacao invalida") && throws([&] { load(ok + "AB,cor,DI#0,0.2\n"); }, "linha invalida") && throws([&] { load("ab" + ok); }, "codigo") &&
                         throws([&] { load(ok + "AB,future,1,12\n"); }, "prazo invalido") && throws([&] { load(ok + "AB,corr,NADA,0.1\n"); }, "NADA") && throws([&] { load(""); }, "vazio") && throws([&] { load(ok + "AB,vol,,x\n"); }, "linha invalida");
        std::filesystem::remove(tmp);
        check(bad, "arquivo incompleto ou errado: recusado, com o motivo");
    }
    // ---- composite, strike em US$ e quanto; media com PTAX final
    using CF = CommodityFx;
    using CP = CommodityPay;
    auto deal = [&](CP pay, CF fx, double K, double T, int days = 0, bool final_ptax = false, double quantity = 1e4) {
        CommodityDeal d;
        d.pair = OIL, d.pay = pay, d.fx = fx, d.K = K, d.t_fix = d.T_pay = T, d.quantity = quantity, d.final_ptax = final_ptax;
        if (days) d.average = daily_average(T, days);
        if (fx == CF::Quanto) d.fixed_fx = 5.5;
        return d;
    };
    GenericMarket still = m;  // vol dos juros em zero: ha formula fechada
    for (auto& c : still.curves) for (auto& r : c.vol) for (double& v : r) v = 0.0;
    const double sc = oil.vol, rho = -0.30;
    {
        const DollarPrice p = commodity_corr(m, OIL);
        check(std::fabs(p.vol - sc) < 1e-12 && std::fabs(p.corr - rho) < 1e-12, "vol e correlacao do preco em US$ recuperadas dos fatores em reais");
        const double T = 2.0, F = future_usd(m, OIL, T), G = fx_fwd(T), P = std::exp(-zero_rate(m, "DI", T) * T), sd = sc * std::sqrt(T), Fq = F * std::exp(-rho * sc * sx * T), K = 75;
        const double us = mtm(still, commodity_trade("t", deal(CP::Call, CF::Dollar, K, T))), qu = mtm(still, commodity_trade("t", deal(CP::Call, CF::Quanto, K, T))), fq = mtm(still, commodity_trade("t", deal(CP::Forward, CF::Quanto, K, T)));
        check(std::fabs(us / (1e4 * P * G * black(F, K, sd)) - 1) < 1e-10, "call com strike em US$ = dolar a termo x Black, com a vol da commodity em US$");
        check(std::fabs(qu / (5.5e4 * P * black(Fq, K, sd)) - 1) < 1e-10 && std::fabs(fq / (5.5e4 * P * (Fq - K)) - 1) < 1e-10 && std::fabs(quanto_future(m, OIL, T) / Fq - 1) < 1e-12, fmt("quanto: call e termo = Black com o futuro ajustado pela correlacao (%.2f -> %.2f)", F, Fq));
        const double full = mtm(m, commodity_trade("t", deal(CP::Forward, CF::Quanto, 1e-9, T))) / (5.5e4 * P);
        check(std::fabs(full / Fq - 1) < 0.01 && full != Fq, fmt("com juros estocasticos o quanto anda pouco (%.3f x %.3f)", full, Fq));
    }
    {  // um dia de media = fixing unico; composite pela razao = a opcao de sempre
        const double T = 1.5, KR = 440;
        double worst = 0.0;
        GenericConfig only = sample::daily_config(400);
        auto same = [&](const CommodityDeal& a, const CommodityDeal& b) {
            const GenericEngine ea(m, {one({commodity_trade("t", a)})}, {}, only), eb(m, {one({commodity_trade("t", b)})}, {}, only);
            for (std::size_t s2 : {0, 5}) {
                const auto x = ea.dump_path(s2).mtm, y = eb.dump_path(s2).mtm;
                for (std::size_t i = 0; i < x.size(); ++i) worst = std::max(worst, std::fabs(x[i] - y[i]) / 1e5);
            }
        };
        for (CP p : {CP::Call, CP::Put}) {
            same(deal(p, CF::Composite, KR, T, 1, true), deal(p, CF::Composite, KR, T));
            same(deal(p, CF::Dollar, 76, T, 1, true), deal(p, CF::Dollar, 76, T));
            same(deal(p, CF::Quanto, 76, T, 1), deal(p, CF::Quanto, 76, T));
        }
        for (CP p : {CP::Call, CP::Put}) same(deal(p, CF::Dollar, 76, T, 1), deal(p, CF::Dollar, 76, T));
        same(deal(CP::Forward, CF::Dollar, 76, T, 1, true), deal(CP::Forward, CF::Dollar, 76, T));
        check(worst < 1e-10, fmt("media de um dia = fixing unico, no caminho inteiro (%.0e)", worst));
        double parity = 0.0;
        for (auto [fx, last, K] : {std::tuple{CF::Composite, true, KR}, {CF::Dollar, true, 76.0}, {CF::Dollar, false, 76.0}, {CF::Quanto, false, 76.0}}) {
            const double c = mtm(m, commodity_trade("t", deal(CP::Call, fx, K, T, 42, last))), p = mtm(m, commodity_trade("t", deal(CP::Put, fx, K, T, 42, last))), f = mtm(m, commodity_trade("t", deal(CP::Forward, fx, K, T, 42, last)));
            parity = std::max(parity, std::fabs(c - p - f) / c);
        }
        check(parity < 1e-10, fmt("call - put = termo, nas quatro formas, sobre a media (%.0e)", parity));
    }
    {  // simulacao independente, dia a dia, sem usar o motor
        const double T = 1.5, P = std::exp(-zero_rate(m, "DI", T) * T);
        const int n = 252, last = 378, first = last - n + 1;  // media longa: e onde a PTAX final e a de cada dia mais diferem
        std::vector<double> fut(n), fx(n);
        for (int j = 0; j < n; ++j) fut[j] = future_usd(m, OIL, (first + j) / 252.0), fx[j] = fx_fwd((first + j) / 252.0);
        const int paths = 100000;
        double sum[7]{}, sq[7]{};
        std::vector<double> z(2 * n);
        for (int s2 = 0; s2 < paths; ++s2) {
            qf::PathRng(77).gaussians(static_cast<std::size_t>(s2 / 2), z);
            const double sg = s2 % 2 ? -1.0 : 1.0;
            double a = 0, b = 0, A = 0, AX = 0, x = 0, mx = 0;
            for (int j = 0; j < n; ++j) {
                const double dt = (j ? 1 : first) / 252.0, u = sg * z[2 * j] * std::sqrt(dt), v = sg * z[2 * j + 1] * std::sqrt(dt);
                a += sx * u, b += sc * (rho * u + std::sqrt(1 - rho * rho) * v);
                const double t = (first + j) / 252.0;
                x = fx[j] * std::exp(a - 0.5 * sx * sx * t);
                const double c = fut[j] * std::exp(b - (0.5 * sc * sc + rho * sc * sx) * t);  // sob a medida em reais
                A += c / n, AX += c * x / n, mx += x / n;
            }
            const double y[7] = {(A - 76) * x, std::max(A - 76, 0.0) * x, std::max(A * x - 440, 0.0), 5.5 * std::max(A - 76, 0.0), AX - 440, std::max(AX - 76 * mx, 0.0), std::max(85 * mx - AX, 0.0)};
            for (int k = 0; k < 7; ++k) sum[k] += y[k] / paths, sq[k] += y[k] * y[k] / paths;
        }
        const CommodityDeal d[7] = {deal(CP::Forward, CF::Dollar, 76, T, n, true), deal(CP::Call, CF::Dollar, 76, T, n, true), deal(CP::Call, CF::Composite, 440, T, n, true), deal(CP::Call, CF::Quanto, 76, T, n), deal(CP::Forward, CF::Composite, 440, T, n), deal(CP::Call, CF::Dollar, 76, T, n), deal(CP::Put, CF::Dollar, 85, T, n)};
        const char* what[7] = {"termo em US$, PTAX final", "call em US$, PTAX final", "call composite, PTAX final", "call quanto", "termo composite, PTAX de cada dia", "call em US$, PTAX de cada dia", "put em US$, PTAX de cada dia"};
        for (int k = 0; k < 7; ++k) {
            const double got = mtm(still, commodity_trade("t", d[k])) / (1e4 * P), se = std::sqrt((sq[k] - sum[k] * sum[k]) / paths);
            check(std::fabs(got - sum[k]) < 3.5 * se + (k == 0 || k == 4 ? 0.0 : 0.012 * sum[k]), std::string("media de um ano, ") + what[k] + fmt(": %.3f x simulacao propria %.3f (erro padrao %.3f)", got, sum[k], se));
        }
        const double a = mtm(still, commodity_trade("t", deal(CP::Forward, CF::Dollar, 76, T, n, true))), b = mtm(still, commodity_trade("t", deal(CP::Forward, CF::Dollar, 76, T, n)));
        check(std::fabs(a - b) > 1e3, fmt("PTAX final x PTAX de cada dia: R$ %.0f x R$ %.0f", a, b));
    }
    {  // no meio da media: 60 dias fixados e 60 por vir, com o que ja fixou acima, no meio e abaixo do strike
        const int n = 60, paths = 100000;
        std::vector<double> fut(n), fx(n), z(2 * n);
        for (int j = 0; j < n; ++j) fut[j] = future_usd(m, OIL, (j + 1) / 252.0), fx[j] = fx_fwd((j + 1) / 252.0);
        const double P = std::exp(-zero_rate(m, "DI", n / 252.0) * n / 252.0);
        for (double seen : {60.0, 80.0, 90.0, 140.0})
            for (CP pay : {CP::Call, CP::Put}) {
                double sum = 0, sq = 0;
                for (int s2 = 0; s2 < paths; ++s2) {
                    qf::PathRng(91).gaussians(static_cast<std::size_t>(s2 / 2), z);
                    double a = 0, b = 0, y = (seen - 80) * 5.3 * 0.5;
                    for (int j = 0; j < n; ++j) {
                        const double q = (s2 % 2 ? -1.0 : 1.0) * std::sqrt(1 / 252.0), t = (j + 1) / 252.0;
                        a += sx * q * z[2 * j], b += sc * q * (rho * z[2 * j] + std::sqrt(1 - rho * rho) * z[2 * j + 1]);
                        y += (fut[j] * std::exp(b - (0.5 * sc * sc + rho * sc * sx) * t) - 80) * fx[j] * std::exp(a - 0.5 * sx * sx * t) / (2 * n);
                    }
                    y = std::max(pay == CP::Call ? y : -y, 0.0), sum += y / paths, sq += y * y / paths;
                }
                auto d = deal(pay, CF::Dollar, 80, n / 252.0, n);
                for (auto& a : d.average) a.weight /= 2;
                for (int j = 0; j < n; ++j) d.average.insert(d.average.begin(), {-j / 252.0, 0.5 / n, seen, 5.3});
                const double got = mtm(still, commodity_trade("t", d)) / (1e4 * P), se = std::sqrt((sq - sum * sum) / paths);
                check(std::fabs(got - sum) < 3.5 * se + 0.005 * 80 * 5.3 * 0.05, fmt("meio da media, ja fixado a US$ %.0f, ", seen) + (pay == CP::Call ? "call" : "put") + fmt(": %.4f x simulacao propria %.4f (erro padrao %.4f)", got, sum, se));
            }
    }
    {  // martingal: a media dos cenarios da o valor de hoje, inclusive no meio da media
        GenericConfig q = cfg;
        q.n_paths = 40000, q.pfe = false;
        double worst = 0.0;
        for (auto [pay, fx, last, K] : {std::tuple{CP::Forward, CF::Quanto, false, 76.0}, {CP::Forward, CF::Dollar, true, 76.0}, {CP::Call, CF::Quanto, false, 76.0}, {CP::Call, CF::Dollar, true, 76.0}, {CP::Call, CF::Dollar, false, 76.0}, {CP::Put, CF::Dollar, false, 80.0}, {CP::Call, CF::Composite, true, 440.0}}) {
            const auto t = commodity_trade("t", deal(pay, fx, K, 1.5, 60, last));
            const auto r = GenericEngine(m, {one({t})}, {}, q).run();
            const double v0 = mtm(m, t);
            for (std::size_t e = 1; e + 1 < r.t.size(); ++e)
                if (r.t[e] < 1.49) worst = std::max(worst, std::fabs(r.sets[0].epe[e] - r.sets[0].ene[e] - v0) / (1e4 * 80 * 5.6));
        }
        check(worst < 0.004, fmt("media dos cenarios descontados = valor de hoje, com juros estocasticos (%.2f%% do notional)", 100 * worst));
    }
    for (int kase = 0; kase < 4; ++kase) {  // sensibilidades: sem CSA, com CSA, vol por prazo, extinguisher com salto
        GenericMarket k = m;
        if (kase == 2) {
            GenericMarket term = base;
            set_vol_term(term.scalars[X], {0.5, 1.0}, {0.22, 0.17, 0.14});
            k = add_commodity(term, oil);
        }
        std::vector<GenericTrade> t;
        int id = 0;
        auto add = [&](const CommodityDeal& d) { t.push_back(commodity_trade("t" + std::to_string(id++), d)); };
        add(deal(CP::Forward, CF::Quanto, 76, 1.25)), add(deal(CP::Forward, CF::Dollar, 74, 1.25, 40, true, -8e3)), add(deal(CP::Call, CF::Quanto, 78, 1.0)), add(deal(CP::Put, CF::Dollar, 75, 1.5, 0, false, -6e3));
        for (CP p : {CP::Call, CP::Put}) add(deal(p, CF::Composite, 430, 1.25, 70, true, p == CP::Call ? 7e3 : -5e3)), add(deal(p, CF::Dollar, 77, 1.25, 70, true)), add(deal(p, CF::Quanto, 77, 1.25, 70)), add(deal(p, CF::Dollar, 77, 1.25, 70, false, p == CP::Call ? 6e3 : -9e3));
        {  // media ja iniciada
            auto d = deal(CP::Call, CF::Composite, 430, 0.25, 63, true);
            for (int j = 0; j < 20; ++j) d.average.insert(d.average.begin(), {-j / 252.0, 1.0 / 63, 79.0 + j % 3});
            for (auto& a : d.average) a.weight = 1.0 / 83;
            add(d), d.fx = CF::Dollar, d.K = 77, add(d);
            d.final_ptax = false;
            for (auto& a : d.average) if (a.value) a.per_value = 5.4;
            add(d), d.K = 83, d.pay = CP::Put, add(d);
        }
        if (kase == 3)
            for (auto& x : t) {
                Extinguisher r;
                r.name = "REF", r.hazard = StepCurve{{1}, {0.05, 0.08}}, r.joint = 0.4, r.recovery = 0.3, r.fx_jump = {FX, 0.3};
                x.extinguisher = r;
            }
        auto n = one(t);
        n.fx_jump = {FX, 0.2};
        if (kase == 1) n.csa = sample::csa(sample::CsaKind::Threshold, 0.0);
        GenericConfig q = cfg;
        q.n_paths = 32, q.pfe = false, q.vega = true;
        const GenericEngine e(k, {n}, {}, q);
        const auto h = e.run(SensMode::Hybrid), f = e.run(SensMode::FullTape);
        double d = 0.0, bump = 0.0;
        auto rel = [](double a, double b, double scale) { return std::fabs(a - b) / scale; };
        auto each = [&](const State& a, const State& b, const VolState& va, const VolState& vb) {
            double sd = 0.0, sv = 0.0, ss = 0.0;
            for (std::size_t c = 0; c < b.curve.size(); ++c) {
                for (std::size_t j = 0; j < b.curve[c].size() && j < a.curve[c].size(); ++j) sd = std::max(sd, std::fabs(b.curve[c][j]));
                for (const auto& row : vb.curve[c]) for (double v : row) sv = std::max(sv, std::fabs(v));
            }
            for (std::size_t c = 0; c < b.curve.size(); ++c) {
                for (std::size_t j = 0; j < b.curve[c].size() && j < a.curve[c].size(); ++j) d = std::max(d, rel(a.curve[c][j], b.curve[c][j], sd));
                for (std::size_t r = 0; r < vb.curve[c].size() && r < va.curve[c].size(); ++r)
                    for (std::size_t j = 0; j < vb.curve[c][r].size() && j < va.curve[c][r].size(); ++j) d = std::max(d, rel(va.curve[c][r][j], vb.curve[c][r][j], sv));
            }
            for (std::size_t x : {C, X}) {
                d = std::max(d, rel(a.scalar[x], b.scalar[x], std::fabs(b.scalar[x])));
                for (double v : vb.sigma[x]) ss = std::max(ss, std::fabs(v));
                for (std::size_t j = 0; j < vb.sigma[x].size(); ++j) d = std::max(d, rel(va.sigma[x][j], vb.sigma[x][j], ss));
            }
        };
        each(h.dcva, f.dcva, h.vcva, f.vcva), each(h.dfva, f.dfva, h.vfva, f.vfva), each(h.ddva, f.ddva, h.vdva, f.vdva);
        for (std::size_t x : {C, X}) {
            State hi = e.state(), lo = hi;
            hi.scalar[x] *= 1 + 1e-6, lo.scalar[x] *= 1 - 1e-6;
            bump = std::max(bump, std::fabs((e.run(SensMode::None, &hi).cva - e.run(SensMode::None, &lo).cva) / (2e-6 * k.scalars[x].S0) / h.dcva.scalar[x] - 1));
            auto vol_at = [&](double b) { GenericMarket g = k; g.scalars[x].vol *= 1 + b; return GenericEngine(g, {n}, {}, q).run().cva; };
            bump = std::max(bump, std::fabs((vol_at(1e-5) - vol_at(-1e-5)) / (2e-5 * k.scalars[x].vol) / h.vcva.scalar[x] - 1));
        }
        const char* name[4] = {"sem CSA", "com CSA", "vol por prazo", "extinguisher com salto"};
        check(d < 1e-8 && bump < 1e-4 && h.dcva.scalar[C] != 0.0 && h.dfva.scalar[C] != 0.0, std::string(name[kase]) + fmt(": as novas formas tem delta e vega do hibrido = fita (%.0e) = bump (%.0e)", d, bump));
    }
    {  // o salto do dolar nao mexe no quanto; no strike em US$ escala tudo
        GenericConfig q = cfg;
        q.pfe = false;
        auto n = one({commodity_trade("t", deal(CP::Call, CF::Quanto, 76, 1.5, 40))}), u = one({commodity_trade("t", deal(CP::Call, CF::Dollar, 76, 1.5, 40, true))});
        const auto a = GenericEngine(m, {n}, {}, q).run(), b = GenericEngine(m, {u}, {}, q).run();
        const double J = 0.25;
        n.fx_jump = u.fx_jump = {FX, J};
        double want = 0.0;
        for (std::size_t e = 0; e + 1 < b.t.size(); ++e) want += u.lgd * (1.0 + J) * std::exp(-J * u.hazard.integral(b.t[e])) * b.sets[0].epe[e] * (std::exp(-u.hazard.integral(b.t[e])) - std::exp(-u.hazard.integral(b.t[e + 1])));
        const double q1 = GenericEngine(m, {n}, {}, q).run().cva, u1 = GenericEngine(m, {u}, {}, q).run().cva;
        check(std::fabs(q1 / a.cva - 1) < 1e-9 && std::fabs(u1 / want - 1) < 5e-3, fmt("dolar +25%% no default: quanto igual (%.0f); strike em US$ %.0f = formula (%.0f)", q1, u1, want));
    }
    {  // um dia de cada vez: os fixings entram em US$
        const auto t0 = commodity_trade("t", deal(CP::Call, CF::Dollar, 70, 5 / 252.0, 4, true));
        auto t = age(t0, 3, m, m);
        const bool two = t && t->flows[0].average[1].value && std::fabs(*t->flows[0].average[1].value - 80.0) < 1e-9 && !t->flows[0].average[2].value && !t->flows[0].per_fixing;
        CommodityDeal d = deal(CP::Call, CF::Dollar, 70, 5 / 252.0, 4, true);
        d.T_pay = 7 / 252.0;
        auto paid = age(commodity_trade("t", d), 5, m, m);
        const double v = paid ? mtm(m, *paid) : 0.0;
        check(two && paid && paid->flows[0].per_fixing && std::fabs(v / (1e4 * x0 * 10 * std::exp(-zero_rate(m, "DI", 2 / 252.0) * 2 / 252)) - 1) < 1e-9, "o trade envelhece: fixings em US$ e, no fim, a PTAX final");
    }
    {  // PTAX de cada dia: cada fixing guarda os dois numeros, e o dolar que ja fixou nao e mais risco
        auto t = age(commodity_trade("t", deal(CP::Call, CF::Dollar, 70, 5 / 252.0, 4)), 3, m, m);
        const bool two = t && t->flows[0].average[1].value && t->flows[0].average[1].per_value && std::fabs(*t->flows[0].average[1].value - 80.0) < 1e-9 && std::fabs(*t->flows[0].average[1].per_value - x0) < 1e-12 && !t->flows[0].average[2].per_value && !t->flows[0].per_fixing;
        const double both = mtm(m, *t);
        GenericMarket up = m;
        up.scalars[X].S0 *= 1.01, up.scalars[C].S0 *= 1.01;
        const double risk = (mtm(up, *t) - both) / (0.01 * both);
        check(two && std::fabs(risk - 0.5) < 0.01, fmt("PTAX de cada dia: preco e PTAX guardados por data; com metade fixada, o dolar pesa %.1f%% do valor", 100 * risk));
        CommodityDeal d = deal(CP::Put, CF::Dollar, 90, 5 / 252.0, 4);
        d.T_pay = 7 / 252.0;
        auto paid = age(commodity_trade("t", d), 5, m, m);
        check(paid && std::fabs(mtm(m, *paid) / (1e4 * x0 * 10 * std::exp(-zero_rate(m, "DI", 2 / 252.0) * 2 / 252)) - 1) < 1e-9, "media completa: vira um valor fixo ate o pagamento");
        double gap = 0.0;  // no meio da media, call - put = NDF, com os mesmos fixings
        for (double K : {60.0, 80.0, 95.0}) {
            auto x = deal(CP::Call, CF::Dollar, K, 10 / 252.0, 10);
            for (int j = 0; j < 10; ++j) x.average.insert(x.average.begin(), {-j / 252.0, 1.0, 78.0 + j % 4, 5.2 + 0.03 * j});
            for (auto& a : x.average) a.weight = 0.05;
            auto y = x, z = x;
            y.pay = CP::Put, z.pay = CP::Forward;
            gap = std::max(gap, std::fabs(mtm(m, commodity_trade("t", x)) - mtm(m, commodity_trade("t", y)) - mtm(m, commodity_trade("t", z))));
        }
        check(gap < 1e-6, fmt("media ja iniciada: call - put = NDF com a PTAX de cada dia (R$ %.0e)", gap));
        auto half = *t;
        half.flows[0].average[0].per_value.reset();
        check(throws([&] { (void)mtm(m, half); }, "sem PTAX"), "fixing passado sem a PTAX: recusado");
    }
    {  // correlacao com o dolar
        NewCommodity soy{"SOJA", "Soja", "bushel", 10.0, 0.20, {{1, 10.3}}, {{FX, -0.20}, {"BRENT", 0.25}, {"DI#0", 0.10}}};
        Snapshot k = s;
        k.market = add_commodity(m, soy);
        Shock up;
        up.commodity_corr = 0.10;
        const GenericMarket b = shocked(k, up).market;
        NewCommodity oil2 = oil, soy2 = soy;
        oil2.corr[FX] = -0.20, soy2.corr[FX] = -0.10;
        const auto o = commodity_corr(b, OIL), p = commodity_corr(b, "SOJABRL");
        const GenericMarket re = add_commodity(add_commodity(base, oil2), soy2);
        check(std::fabs(o.corr + 0.20) < 1e-12 && std::fabs(p.corr + 0.10) < 1e-12 && std::fabs(o.vol - 0.34) < 1e-12 && std::fabs(b.corr.rho(OIL, "SOJABRL") - re.corr.rho(OIL, "SOJABRL")) < 1e-12 && std::fabs(b.scalars[C].vol - re.scalars[C].vol) < 1e-12,
              "choque de correlacao = refazer o mercado com a correlacao nova");
        const double q0 = mtm(k.market, commodity_trade("t", deal(CP::Forward, CF::Quanto, 76, 2.0))), q1 = mtm(b, commodity_trade("t", deal(CP::Forward, CF::Quanto, 76, 2.0)));
        const double u0 = mtm(k.market, commodity_trade("t", deal(CP::Call, CF::Dollar, 76, 2.0))), u1 = mtm(b, commodity_trade("t", deal(CP::Call, CF::Dollar, 76, 2.0)));
        check(q0 - q1 > 1e4 && std::fabs(u1 / u0 - 1) < 1e-3, fmt("correlacao +10 pontos: o termo quanto vale R$ %.0f a menos; a call com strike em US$ quase nao muda", q0 - q1));
    }
    {
        auto bad = [&](CommodityDeal d, const char* part) { return throws([&] { (void)mtm(m, commodity_trade("t", d)); }, part); };
        auto a = deal(CP::Call, CF::Quanto, 76, 1.0), b = deal(CP::Call, CF::Dollar, 76, 1.0), c = deal(CP::Call, CF::Dollar, 0, 1.0), d = deal(CP::Call, CF::Dollar, 76, 1.0, 20, true);
        a.fixed_fx = 0, b.fixed_fx = 5, d.average[3].t = d.average[2].t;
        GenericTrade t = commodity_trade("t", deal(CP::Call, CF::Quanto, 76, 1.0));
        t.flows[0].per = "BRENTBRL";
        check(bad(a, "cambio fixo") && bad(b, "cambio fixo") && bad(c, "strike > 0") && bad(d, "fora de ordem") && bad(deal(CP::Call, CF::Dollar, 0, 1.0, 20), "strike > 0") && bad(deal(CP::Call, CF::Dollar, 76, 1.0, 0, true), "PTAX final") &&
                  bad(deal(CP::Call, CF::Quanto, 76, 1.0, 20, true), "PTAX final") && throws([&] { (void)mtm(m, t); }, "saltando"), "contratos inconsistentes sao recusados, com o motivo");
    }
    std::printf("\n%s\n", g_failures ? (std::to_string(g_failures) + " FALHA(S)").c_str() : "TUDO OK");
    return g_failures != 0;
} catch (const std::exception& e) {
    std::printf("[FALHOU] excecao: %s\n", e.what());
    return 1;
}
