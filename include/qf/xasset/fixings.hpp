#pragma once
// =============================================================================
//  Fixings oficiais: a PTAX e o preço de liquidação da commodity
// =============================================================================
//
//  O contrato não liquida pelo spot do nosso fechamento, e sim por um número publicado: a PTAX venda do Banco
//  Central, o ajuste da bolsa. Na data de fixing já passada vale esse número. O Monte Carlo só sorteia o que é futuro.
//
//  CSV: data,ativo,valor          data AAAA-MM-DD, só dias úteis
//     USDBRL    PTAX venda, R$ por US$
//     BRENT     preço oficial em US$ por unidade (o código, sem BRL)
//     EQ1       qualquer outro ativo do mercado, em reais
//
//  Ativo que o arquivo não cita usa o spot do fechamento. Ativo citado com data faltando é ERRO: melhor parar a
//  noite do que trocar a PTAX pelo spot sem ninguém saber.

#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>

namespace qf::xa::gmc {

struct OfficialFixings {
    std::map<std::string, std::map<int, double>> values;  // ativo -> dia (mesma contagem de Snapshot::day) -> valor

    bool empty() const { return values.empty(); }
    std::optional<double> find(const std::string& asset, int day) const {
        const auto a = values.find(asset);
        if (a == values.end()) return std::nullopt;
        const auto d = a->second.find(day);
        if (d == a->second.end()) return std::nullopt;
        return d->second;
    }
    // Sem o ativo: vazio. Com o ativo e sem a data: erro
    std::optional<double> need(const std::string& asset, int day) const {
        const auto v = find(asset, day);
        if (!v && values.count(asset)) throw std::invalid_argument("fixings: falta " + asset + " no dia util " + std::to_string(day) + " (0 = primeiro dia da rodada)");
        return v;
    }
};

// `day_of`: data AAAA-MM-DD -> número do dia útil, com o calendário de quem chama
inline OfficialFixings read_fixings(const std::string& path, const std::function<int(const std::string&)>& day_of) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("fixings: nao abri " + path);
    OfficialFixings o;
    std::string line;
    bool header = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (!header) {
            if (line != "data,ativo,valor") throw std::invalid_argument("fixings: esperava o cabecalho data,ativo,valor");
            header = true;
            continue;
        }
        const auto a = line.find(','), b = line.rfind(',');
        double v = 0.0;
        std::size_t used = 0;
        try {
            if (a == std::string::npos || b == a) throw std::invalid_argument("colunas");
            v = std::stod(line.substr(b + 1), &used);
            if (used != line.size() - b - 1 || !(v > 0.0) || !std::isfinite(v)) throw std::invalid_argument("valor");
        } catch (const std::exception&) {
            throw std::invalid_argument("fixings: linha invalida: " + line);
        }
        if (!o.values[line.substr(a + 1, b - a - 1)].emplace(day_of(line.substr(0, a)), v).second)
            throw std::invalid_argument("fixings: ativo e data repetidos: " + line);
    }
    if (o.empty()) throw std::invalid_argument("fixings: arquivo vazio: " + path);
    return o;
}

}  // namespace qf::xa::gmc
