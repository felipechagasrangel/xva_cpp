#pragma once
// CONFIGURAÇÃO do Monte Carlo, funding e crédito próprio, e o vetor de estado (que é também o do gradiente).

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "qf/xasset/gmc/trades.hpp"

namespace qf::xa::gmc {

struct FundingCurves {
    StepCurve borrow{{1, 3, 5, 10}, {0.012, 0.012, 0.012, 0.012, 0.012}};
    StepCurve lend{{1, 3, 5, 10}, {0.004, 0.004, 0.004, 0.004, 0.004}};
};

struct OwnCredit {  // o nosso default. hazard 0: CVA unilateral e DVA = 0
    StepCurve hazard = flat_curve(0.0);
    double lgd = 0.6;
};

// Datas em que há exposição e chamada de margem.
//  Monthly, Biweekly, Weekly, Daily   a cada 21, 10, 5 e 1 dia útil. As duas do meio têm também as datas mensais, porque as curvas
//            andam em baldes de 21 dias e os perfis saem por mês.
//  FromCsa   a frequência do CSA; com mais de um, a menor; sem CSA, Monthly.
// O CSA que chama na frequência da grade, ou mais vezes, chama em toda data. O que chama menos segue o próprio calendário.
enum class GridKind { Monthly, Biweekly, Weekly, Daily, FromCsa };
inline int grid_step(GridKind g) { return g == GridKind::Daily ? 1 : g == GridKind::Weekly ? 5 : g == GridKind::Biweekly ? 10 : kDaysPerBucket; }
inline const char* grid_name(GridKind g) { return g == GridKind::Daily ? "daily" : g == GridKind::Weekly ? "weekly" : g == GridKind::Biweekly ? "biweekly" : "monthly"; }
enum class SensMode { None, Hybrid, FullTape };
// Como tratar o salto do MTA nos deltas (de todo VA que depende do colateral), quando GenericConfig::mta_smooth = w > 0.
// d = exigido - saldo; a faixa é |d| entre MTA (1 - w/2) e MTA (1 + w/2).
//  Trigger   troca o gatilho por um smoothstep na própria simulação. Muda o preço, e o delta tem
//            variância enorme com w pequeno: d saldo/d saldo anterior chega a ~ -1.5/w na faixa,
//            e esses fatores se MULTIPLICAM de uma chamada para a outra.
//  Boundary  a simulação e os XVAs ficam exatos. O adjunto ganha o termo que a derivada pathwise
//            perde. A média é sobre o NÍVEL do MTA, um só por caminho: MTA (1 + s), com s na
//            faixa. Em cada nível crítico s* do caminho (onde alguma chamada deixa de ocorrer), soma
//              K_w(s*) * [XVA(MTA logo abaixo) - XVA(MTA logo acima)] * ds*,   s* = |d|/MTA - 1.
//            Refaz só a recursão escalar do saldo. Decisões que viram juntas (V entre os
//            thresholds: d se repete data após data) contam como UM salto. Variância ~ 1/w.
enum class MtaMethod { Trigger, Boundary };
// Conjunto em que o funding se compensa. NettingSet: peso Q_C Q_B. Portfolio: líquido do livro,
// peso Q_B (o default de UMA contraparte não encerra o funding do livro).
enum class FundingScope { NettingSet, Portfolio };
// Colateral no FVA. None: F = V. FromCsa: F = V - C_fund, conforme Csa::rehypothecation.
enum class FundingCollateral { None, FromCsa };

// CAPITAL (KVA, capital.hpp). Desligado com cost = 0.
enum class CapitalMethod { Epe, AddOn };  // EAD: proxy pela EPE, ou SA-CCR simplificado
enum class SupervisoryClass { Fx, Equity, Commodity };  // ação de uma empresa; commodity que não é energia elétrica
struct CapitalWeights {
    double ccr = 0.0, cva = 0.0;  // peso de risco do crédito de contraparte e o do CVA
    std::optional<CapitalMethod> method;  // sem valor: o de CapitalTerms
};
struct CapitalTerms {
    double cost = 0.0;    // gamma: retorno exigido sobre o capital, ao ano, acima do que ele já rende
    double ratio = 0.08;  // capital exigido / RWA. Com os adicionais de capital, mais
    double alpha = 1.4;
    CapitalMethod method = CapitalMethod::Epe;
    std::vector<CapitalWeights> weights;              // um por netting set
    std::map<std::string, SupervisoryClass> classes;  // só em AddOn: a classe de cada ativo da carteira
    double cva_rho = 0.5, cva_scale = 0.65;           // BA-CVA reduzido
};

struct GenericConfig {
    std::size_t n_paths = 2000;  // cenários (com antithetic, metade é o par -Z; precisa ser par)
    std::uint64_t seed = 20261225;
    bool antithetic = true;
    GridKind grid = GridKind::Monthly;
    FundingScope funding = FundingScope::NettingSet;
    FundingCollateral funding_collateral = FundingCollateral::None;
    OwnCredit own;
    bool survival_weighting = true;             // first-to-default (ver MEDIDAS no topo)
    StepCurve col_spread_rec = flat_curve(0.0);   // pago sobre o colateral recebido, além do numerário
    StepCurve col_spread_post = flat_curve(0.0);  // ganho sobre o colateral entregue
    unsigned n_threads = 0;         // 0: todos, menos XVA_NUCLEOS_LIVRES (qf/threads.hpp)
    std::size_t batch = 32;         // sorteios por lote: só afeta a divisão do trabalho entre threads
    bool pfe = true;
    double pfe_quantile = 0.95;
    bool pfe_grid = false;          // PFE em todas as datas de exposição da grade, e não só nas mensais (GenericResult::t_pfe)
    bool path_exposures = false;    // guarda a exposição do PFE de cada cenário nas datas mensais (NettingSetResult::exposure)
    // Largura w da faixa de suavização do MTA, como fração do MTA (ver MtaMethod). 0 = regra
    // contratual exata e derivada pathwise pura. O rounding continua um degrau, sem tratamento
    // (ver groups_with_rounding()).
    double mta_smooth = 0.0;
    MtaMethod mta_method = MtaMethod::Boundary;
    bool vega = false;              // calcula também as vegas (híbrido e fita). Desligado: custo zero
    bool full_correlation = false;  // sorteia e correlaciona TODOS os fatores (só para teste/benchmark)
    // Grade mensal com datas de pagamento, fixing e reset em qualquer dia útil: viram nós extras, sem
    // exposição própria (os XVAs continuam integrados nos meses). Sem isto, data fora do mês é erro.
    bool event_nodes = false;
    // Sorteios que não mudam quando a CARTEIRA muda (para comparar dias, ver explain.hpp). Cada
    // cenário tem um browniano fixo por fator do mercado, e a grade só escolhe em que dias olhar.
    // O padrão usa a ordem dos fatores ativos e dos passos: um trade novo troca todos os cenários.
    bool stable_draws = false;
    // Cap e floor de CDI e SOFR 1D: a variância da fórmula inclui o que a taxa anda dentro do mês, que a grade não simula
    // (cap_floor.md §5). false: só a variância dos cenários, para comparar a fórmula com a simulação
    bool intramonth = true;
    // A variância das opções inclui a dos juros, que a calibração desconta da vol cotada (opcoes_de_cambio.md §3).
    // false: só a vol do ativo
    bool option_rate_vol = true;
    // O câmbio fixa num dia e só é pago depois (média, NDF), e os juros andam junto com ele nesse intervalo (asiaticas.md §2).
    // false: o termo puro de cada dia
    bool fixing_lag = true;
    CapitalTerms capital;            // KVA. Não entra em GenericResult::total()
    bool path_values = false;        // guarda os VAs de cada cenário em GenericResult::paths (para percentis)
    bool path_values_by_set = false; // idem, separados por netting set, em NettingSetResult::paths. Pede FundingScope::NettingSet
    bool gradients_by_set = false;   // híbrido: deltas e vegas também por netting set, em GenericResult::by_set. Pede FundingScope::NettingSet
    std::vector<std::size_t> trace;  // cenários a registrar durante run() (depuração)
};

// Estado inicial, e também o tipo do gradiente. curve[c]: f0 (ou spread, se derivada).
struct State {
    std::vector<std::vector<double>> curve;
    std::vector<double> scalar;
};
inline double dot(const State& a, const State& b) {
    double s = 0.0;
    for (std::size_t c = 0; c < a.curve.size(); ++c)
        for (std::size_t j = 0; j < a.curve[c].size(); ++j) s += a.curve[c][j] * b.curve[c][j];
    for (std::size_t x = 0; x < a.scalar.size(); ++x) s += a.scalar[x] * b.scalar[x];
    return s;
}
inline State axpy(const State& a, double e, const State& d) {
    State r = a;
    for (std::size_t c = 0; c < a.curve.size(); ++c)
        for (std::size_t j = 0; j < a.curve[c].size(); ++j) r.curve[c][j] += e * d.curve[c][j];
    for (std::size_t x = 0; x < a.scalar.size(); ++x) r.scalar[x] += e * d.scalar[x];
    return r;
}

// Volatilidades do mercado, e também o tipo do seu gradiente: curve[c][k][d] (vazio nas curvas
// derivadas; d = 0 não é usado) e a vol de cada ativo.
template <class T>
struct VolSet {
    std::vector<std::vector<std::vector<T>>> curve;
    std::vector<T> scalar;              // nível
    std::vector<std::vector<T>> sigma;  // [ativo][faixa]: a vol da faixa. Num gradiente, scalar = sum sigma * vol_shape
};
using VolState = VolSet<double>;
// Só curvas e níveis. O efeito de mexer numa faixa é sigma[x][b] vezes a mudança dela.
inline double dot(const VolState& a, const VolState& b) {
    double s = 0.0;
    for (std::size_t c = 0; c < a.curve.size(); ++c)
        for (std::size_t k = 0; k < a.curve[c].size(); ++k)
            for (std::size_t d = 0; d < a.curve[c][k].size(); ++d) s += a.curve[c][k][d] * b.curve[c][k][d];
    for (std::size_t x = 0; x < a.scalar.size(); ++x) s += a.scalar[x] * b.scalar[x];
    return s;
}

}  // namespace qf::xa::gmc
