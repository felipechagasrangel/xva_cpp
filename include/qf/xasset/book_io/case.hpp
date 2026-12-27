#pragma once
// O CASO: uma pasta de CSVs lida e conferida, pronta para calcular. Formato em docs/integracao/formato_da_carteira.md

#include <map>
#include <string>
#include <vector>

#include "qf/xasset/book_io/calendar.hpp"
#include "qf/xasset/book_io/table.hpp"
#include "qf/xasset/explain.hpp"

namespace qf::xa::book_io {

struct LoadedTrade {
    std::string id, set, product;
    int line = 0;              // em trades.csv
    double notional_brl = 0.0;  // tamanho, em reais ao câmbio de hoje: a escala das diferenças
    gmc::GenericTrade trade;
    std::vector<std::pair<std::string, gmc::GenericTrade>> legs;  // só swap: cada perna sozinha
};

struct Case {
    std::string folder;
    BusinessCalendar calendar = BusinessCalendar::national();
    long today = 0;
    gmc::Snapshot data;  // mercado, crédito, funding, fixings e carteiras. Snapshot::day = 0 é hoje
    gmc::GenericConfig config;
    std::vector<LoadedTrade> trades;
    std::map<std::string, int> curve_days;  // até que dia útil cada curva foi informada
    Issues issues;

    double years(long day) const { return calendar.between(today, day) / double(gmc::kDaysPerYear); }
};

}  // namespace qf::xa::book_io
