#pragma once
// Mercado BRL de exemplo (números ilustrativos, não são dados de mercado reais).
//
//   curvas:  0 DI (pré, 252)   1 IPCA (cupom de IPCA / DAP, 252)   2 USD (cupom cambial, linear 360)
//   spots:   0 USDBRL (estrangeira = cupom cambial)   1 IPCA número-índice (estrangeira = juro real)

#include "qf/xasset/market.hpp"

namespace qf::xa {

inline Market example_brl_market() {
    Market m;
    m.rates.push_back({"DI",
                       {0.25, 0.5, 1, 2, 3, 5, 10},
                       {0.1490, 0.1475, 0.1440, 0.1385, 0.1360, 0.1355, 0.1370},
                       Compounding::Exp252,
                       0.15,
                       0.018});
    m.rates.push_back({"IPCA",
                       {0.5, 1, 2, 3, 5, 10},
                       {0.0870, 0.0820, 0.0770, 0.0745, 0.0725, 0.0705},
                       Compounding::Exp252,
                       0.10,
                       0.012});
    m.rates.push_back({"USD",
                       {0.25, 0.5, 1, 2, 3, 5},
                       {0.0560, 0.0565, 0.0575, 0.0590, 0.0605, 0.0630},
                       Compounding::Linear360,
                       0.05,
                       0.009});
    m.spots.push_back({"USDBRL", 5.40, 0.16, 2, 0.0});
    m.spots.push_back({"IPCAidx", 7100.0, 0.02, 1, 0.0});
    //            DI     IPCA   USD    USDBRL IPCAidx
    m.corr = {{1.00, 0.60, 0.15, 0.35, 0.10},
              {0.60, 1.00, 0.10, 0.20, -0.30},
              {0.15, 0.10, 1.00, -0.25, 0.00},
              {0.35, 0.20, -0.25, 1.00, 0.05},
              {0.10, -0.30, 0.00, 0.05, 1.00}};
    return m;
}

}  // namespace qf::xa
