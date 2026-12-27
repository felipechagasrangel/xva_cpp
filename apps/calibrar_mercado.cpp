// Calibra vols e correlacoes do Monte Carlo HJM e grava o arquivo de mercado que os outros programas leem.
//   calibrar_mercado MERCADO.txt HISTORIA.csv [--quotes VOLS.csv] [-o SAIDA.txt]
//                    [--currencies MOEDAS.csv] [--from AAAA-MM-DD] [--to AAAA-MM-DD] [--half-life ANOS] [--obs-per-year N] [--fx-expiry ANOS]
// --currencies: moedas sem curva propria, de termo ou premissa (currency.hpp). Entram com taxa deterministica.
// Sem --quotes: vol historica (medida real, PFE). Com --quotes: nivel das opcoes (neutra ao risco, CVA e FVA).
#include <cstdio>
#include <cstring>
#include <filesystem>

#include "qf/xasset/currency.hpp"
#include "qf/xasset/hjm_calibration.hpp"

using namespace qf::xa::gmc;

int main(int argc, char** argv) try {
    std::vector<std::string> pos;
    std::string quotes, out, currencies;
    HistoryOptions opt;
    double fx_expiry = 0.0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a[0] != '-') { pos.push_back(a); continue; }
        if (i + 1 >= argc) throw std::invalid_argument("falta o valor de " + a);
        const std::string v = argv[++i];
        if (a == "--quotes") quotes = v;
        else if (a == "-o") out = v;
        else if (a == "--currencies") currencies = v;
        else if (a == "--from") opt.from = v;
        else if (a == "--to") opt.to = v;
        else if (a == "--half-life") opt.half_life = std::stod(v);
        else if (a == "--obs-per-year") opt.obs_per_year = std::stod(v);
        else if (a == "--fx-expiry") fx_expiry = std::stod(v);
        else throw std::invalid_argument("opcao desconhecida: " + a);
    }
    if (pos.size() != 2) throw std::invalid_argument("uso: calibrar_mercado MERCADO.txt HISTORIA.csv [--quotes VOLS.csv] [-o SAIDA.txt]");
    if (!out.empty() && std::filesystem::exists(out) && std::filesystem::equivalent(out, pos[0]))
        throw std::invalid_argument("a saida nao pode ser o proprio arquivo de mercado de entrada");
    const MarketText in = read_market(pos[0]);
    std::size_t M = 0;
    for (const auto& c : in.market.curves) M = std::max(M, c.tenors());
    if (opt.to.empty()) opt.to = in.date;  // nada de depois da data do mercado
    const HistoryFit h = estimate_history(qf::xa::load_history(pos[1]), brl_history(), M, opt);
    GenericMarket m = with_history(in.market, h);

    std::printf("HISTORIA  %s a %s, %zu variacoes (%.1f por ano), %.0f efetivas: cada vol tem erro padrao de %.0f%%\n\n",
                h.from.c_str(), h.to.c_str(), h.n_obs, h.obs_per_year, h.n_eff, 100 * h.vol_se());
    std::printf("  vol total da forward (bp/ano)     6m     1y     2y     5y    10y   variancia explicada pelos fatores\n");
    for (std::size_t c = 0; c < h.curves.size(); ++c) {
        std::printf("  %-28s", h.curves[c].c_str());
        for (std::size_t d : {6u, 12u, 24u, 60u, 119u}) {
            double s = 0.0;
            for (const auto& v : h.vol[c]) s += v[std::min<std::size_t>(d, M - 1)] * v[std::min<std::size_t>(d, M - 1)];
            std::printf("%7.0f", 1e4 * std::sqrt(s));
        }
        std::printf("  ");
        double sum = 0.0;
        for (double e : h.explained[c]) std::printf(" %.1f%%", 100 * e), sum += e;
        std::printf("  (soma %.1f%%)\n", 100 * sum);
    }
    for (std::size_t s = 0; s < h.scalars.size(); ++s) std::printf("  vol de %-10s %.2f%%\n", h.scalars[s].c_str(), 100 * h.scalar_vol[s]);
    if (h.corr_fix > 0.0) std::printf("  correlacao corrigida para ser valida: maior mudanca %.4f\n", h.corr_fix);

    std::vector<std::string> notes{"Gerado por calibrar_mercado. Curvas e precos de hoje: os do arquivo de entrada.",
                                   "Formato dos fatores e correlacoes: historia de " + h.from + " a " + h.to + "."};
    qf::xa::ImpliedQuotes pair_quotes;
    if (quotes.empty()) {
        notes.push_back("Vols: HISTORICAS (medida real: PFE).");
        std::printf("\nSem --quotes: vols historicas. Servem para PFE; CVA e FVA pedem vol de opcao.\n");
    } else {
        qf::xa::ImpliedQuotes q = qf::xa::load_implied_quotes(quotes);
        for (auto it = q.spots.begin(); it != q.spots.end();) {  // pares que so existem depois de --currencies
            const bool known = std::any_of(m.scalars.begin(), m.scalars.end(), [&](const auto& s) { return s.name == it->factor; });
            if (known) { ++it; continue; }
            if (currencies.empty()) throw std::invalid_argument("cotacao de " + it->factor + ", que nao esta no mercado (use --currencies)");
            pair_quotes.spots.push_back(*it), it = q.spots.erase(it);
        }
        const ImpliedFit x = calibrate_implied(m, q, fx_expiry);
        std::printf("\nOPCOES\n\n  %-8s %9s %7s %12s %12s %12s %9s\n", "fator", "expiry", "tenor", "cotada", "historica", "calibrada", "erro");
        for (const auto& c : x.quotes) {
            const double u = c.rate ? 1e4 : 1e2;
            char t[16] = "-";
            if (c.rate) std::snprintf(t, sizeof t, "%.2f", c.tenor);
            std::printf("  %-8s %9.2f %7s %9.2f %s %9.2f %s %9.2f %s %8.2f%%\n", c.factor.c_str(), c.expiry, t, u * c.market, c.rate ? "bp" : "% ",
                        u * c.before, c.rate ? "bp" : "% ", u * c.model, c.rate ? "bp" : "% ", 100 * (c.model / c.market - 1.0));
        }
        for (const auto& l : x.levels) {
            std::printf("\n  %s, multiplicador da vol historica por tenor: ", l.curve.c_str());
            for (std::size_t i = 0; i < l.g.size(); ++i) std::printf(" %.2fy=%.2f", l.knot[i], l.g[i]);
        }
        std::printf("\n");
        for (const auto& l : x.levels)
            for (double g : l.g)
                if (g < 0.2 || g > 5.0) { std::printf("  ATENCAO: multiplicador extremo em %s. As vols cotadas nao combinam entre si ou com a historia.\n", l.curve.c_str()); break; }
        for (const auto& c : x.quotes)
            if (c.rate && std::fabs(c.model / c.market - 1.0) > 0.01) std::printf("  ATENCAO: %s %.2fy x %.2fy nao fecha (%.1f%%).\n", c.factor.c_str(), c.expiry, c.tenor, 100 * (c.model / c.market - 1.0));
        for (const auto& s : x.market.scalars) {
            std::printf("  vol de %s no motor:", s.name.c_str());
            for (std::size_t b = 0; b < s.vol_steps(); ++b) {
                std::printf(" %.2f%%", 100 * s.sigma(b));
                if (b + 1 < s.vol_steps()) std::printf(" ate %.2fy,", s.vol_shape.edges[b]);
            }
            std::printf(" (a historica era %.2f%%)\n", 100 * m.scalars[m.scalar(s.name)].vol);
        }
        for (const auto& k : x.kept) std::printf("  sem cotacao, vol historica: %s\n", k.c_str());
        m = x.market;
        std::string kept;
        for (const auto& k : x.kept) kept += " " + k;
        notes.push_back("Vols: nivel das opcoes de " + std::filesystem::path(quotes).filename().string() + " (neutra ao risco: CVA e FVA)." + (kept.empty() ? "" : " Historicas, por falta de cotacao:" + kept + "."));
    }
    if (!currencies.empty()) {
        std::vector<CurrencyReport> rep;
        m = add_currencies(m, currencies, &rep, quotes.empty());
        if (!pair_quotes.spots.empty()) m = calibrate_implied(m, pair_quotes, fx_expiry).market;
        std::printf("\nMOEDAS SEM CURVA PROPRIA\n\n  %-8s %10s %8s %34s %34s\n", "par", "spot", "vol", "taxa implicita 1y / 5y / 10y", "origem da curva");
        for (const auto& c : rep) {
            const auto& f = m.curves[m.curve(m.scalars[m.scalar(c.pair)].drift.foreign)].f0;
            auto zero = [&](std::size_t n) {
                double z = 0.0;
                n = std::min(n, f.size());
                for (std::size_t k = 0; k < n; ++k) z += f[k] / double(n);
                return 100 * z;
            };
            std::printf("  %-8s %10.5g %7.1f%% %15.2f%% / %5.2f%% / %5.2f%% %34s\n", c.pair.c_str(), c.S0, 100 * m.scalars[m.scalar(c.pair)].vol, zero(12), zero(60), zero(120), c.source.c_str());
            if (c.last_quote > 0.0) std::printf("           termo ate %.2f anos; depois, o ultimo diferencial de juros e mantido\n", c.last_quote);
            notes.push_back(c.pair + ": curva de " + c.source + ", taxa deterministica.");
        }
    }
    if (!out.empty()) {
        write_market(out, in.date, m, notes);
        std::printf("\nGravado em %s\n", out.c_str());
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "calibrar_mercado: %s\n", e.what());
    return 1;
}
