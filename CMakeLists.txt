cmake_minimum_required(VERSION 3.20)
project(aad_monte_carlo LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

include(cmake/CompilerFlags.cmake)
find_package(Threads REQUIRED)

# Biblioteca header-only: aad/ (núcleo do AAD) e qf/ (modelos, produtos, motor MC)
add_library(aadmc INTERFACE)
target_include_directories(aadmc INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(aadmc INTERFACE Threads::Threads)

function(add_app name)
  add_executable(${name} apps/${name}.cpp)
  target_link_libraries(${name} PRIVATE aadmc)
  xva_apply_flags(${name})
endfunction()

add_app(demo_swap)
add_app(demo_cap)
add_app(demo_options)
add_app(demo_ndf)
add_app(demo_memory)
add_app(demo_brl)
add_app(demo_calibration)
target_compile_definitions(demo_calibration PRIVATE XVA_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")

enable_testing()
add_executable(tests tests/test_main.cpp)
target_link_libraries(tests PRIVATE aadmc)
xva_apply_flags(tests)
add_test(NAME all COMMAND tests)

add_executable(tests_xasset tests/test_xasset.cpp)
target_link_libraries(tests_xasset PRIVATE aadmc)
xva_apply_flags(tests_xasset)
add_test(NAME xasset COMMAND tests_xasset)

# Ferramenta: data/raw/* -> data/market_history.csv
add_executable(build_market_data tools/build_market_data.cpp)
xva_apply_flags(build_market_data)

add_executable(tests_calibration tests/test_calibration.cpp)
target_link_libraries(tests_calibration PRIVATE aadmc)
target_compile_definitions(tests_calibration PRIVATE XVA_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
xva_apply_flags(tests_calibration)
add_test(NAME calibration COMMAND tests_calibration)

add_app(demo_xva)
target_compile_definitions(demo_xva PRIVATE XVA_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")

add_executable(tests_xva tests/test_xva.cpp)
target_link_libraries(tests_xva PRIVATE aadmc)
target_compile_definitions(tests_xva PRIVATE XVA_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
xva_apply_flags(tests_xva)
add_test(NAME xva COMMAND tests_xva)

# exemplo à mão do docs/conceitos/exemplo_a_mao.md: imprime as tabelas e confere com a biblioteca
add_app(exemplo_a_mao)
add_test(NAME exemplo COMMAND exemplo_a_mao)

# HJM gaussiano com drift discreto (docs/arquitetura/guia_hjm_mensal.md)
add_app(demo_hjm)
add_executable(tests_hjm tests/test_hjm.cpp)
target_link_libraries(tests_hjm PRIVATE aadmc)
xva_apply_flags(tests_hjm)
add_test(NAME hjm COMMAND tests_hjm)

# HJM multifator (Musiela, PCA) x Hull-White multifator markoviano (docs/conceitos/hjm_multifator_vs_hull_white.md)
add_app(demo_modelos)
target_compile_definitions(demo_modelos PRIVATE XVA_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
add_executable(tests_hjm_mf tests/test_hjm_mf.cpp)
target_link_libraries(tests_hjm_mf PRIVATE aadmc)
target_compile_definitions(tests_hjm_mf PRIVATE XVA_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
xva_apply_flags(tests_hjm_mf)
add_test(NAME hjm_mf COMMAND tests_hjm_mf)
add_executable(tests_wwr tests/test_wwr.cpp)
target_link_libraries(tests_wwr PRIVATE aadmc)
target_compile_definitions(tests_wwr PRIVATE XVA_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
xva_apply_flags(tests_wwr)
add_test(NAME wwr COMMAND tests_wwr)

# Monte Carlo genérico dirigido por metadados: híbrido x fita completa x bump (docs/arquitetura/arquitetura_xva_aad_producao.md)
add_app(demo_generic_mc)
add_executable(tests_generic_mc tests/test_generic_mc.cpp)
target_link_libraries(tests_generic_mc PRIVATE aadmc)
xva_apply_flags(tests_generic_mc)
add_test(NAME generic_mc COMMAND tests_generic_mc base)
add_test(NAME generic_mc_estresse COMMAND tests_generic_mc estresse)
add_test(NAME generic_mc_vega COMMAND tests_generic_mc vega)

# Carteiras dia a dia: explain, slippage e armazenamento (docs/arquitetura/explain_diario.md)
add_app(demo_carteiras)
add_app(demo_memoria)
add_executable(tests_explain tests/test_explain.cpp)
target_link_libraries(tests_explain PRIVATE aadmc)
xva_apply_flags(tests_explain)
add_test(NAME explain COMMAND tests_explain)
add_executable(tests_explain_commodity tests/test_explain_commodity.cpp)
target_link_libraries(tests_explain_commodity PRIVATE aadmc)
xva_apply_flags(tests_explain_commodity)
add_test(NAME explain_commodity COMMAND tests_explain_commodity ${CMAKE_SOURCE_DIR}/data ${CMAKE_BINARY_DIR}/explain_commodity)

# Cotacao intraday: XVA incremental e distribuicao do FVA (docs/arquitetura/cotacao_intraday.md)
add_app(demo_quote)
add_executable(tests_quote tests/test_quote.cpp)
target_link_libraries(tests_quote PRIVATE aadmc)
xva_apply_flags(tests_quote)
add_test(NAME quote COMMAND tests_quote)
add_executable(tests_pfe tests/test_pfe.cpp)
target_link_libraries(tests_pfe PRIVATE aadmc)
xva_apply_flags(tests_pfe)
add_test(NAME pfe COMMAND tests_pfe)
add_executable(tests_csa tests/test_csa.cpp)
target_link_libraries(tests_csa PRIVATE aadmc)
xva_apply_flags(tests_csa)
add_test(NAME csa COMMAND tests_csa)

# Derivadas por netting set, com varios na mesma simulacao
add_executable(tests_gradients_by_set tests/test_gradients_by_set.cpp)
target_link_libraries(tests_gradients_by_set PRIVATE aadmc)
xva_apply_flags(tests_gradients_by_set)
add_test(NAME gradients_by_set COMMAND tests_gradients_by_set ${CMAKE_SOURCE_DIR}/data/carteira_exemplo)

# Carteira de verdade: pasta de CSVs -> conferencia, calculo e comparacao (docs/integracao/)
add_app(calcular_carteira)
add_app(comparar_referencia)
add_app(agrupar_carteira)

# Commodity em dolar liquidada em reais (docs/conceitos/commodities.md)
add_executable(tests_commodity tests/test_commodity.cpp)
target_link_libraries(tests_commodity PRIVATE aadmc)
xva_apply_flags(tests_commodity)
add_test(NAME commodity COMMAND tests_commodity ${CMAKE_SOURCE_DIR}/data)

# Cap e floor de CDI e SOFR (docs/conceitos/cap_floor.md)
add_executable(tests_cap_floor tests/test_cap_floor.cpp)
target_link_libraries(tests_cap_floor PRIVATE aadmc)
xva_apply_flags(tests_cap_floor)
add_test(NAME cap_floor COMMAND tests_cap_floor)

# SOFR com vol propria (docs/conceitos/taxas_flutuantes.md)
add_executable(tests_sofr_vol tests/test_sofr_vol.cpp)
target_link_libraries(tests_sofr_vol PRIVATE aadmc)
xva_apply_flags(tests_sofr_vol)
add_test(NAME sofr_vol COMMAND tests_sofr_vol)

# Vol dos juros nas opcoes sobre a media, em US$ e no quanto
add_executable(tests_asian_rates tests/test_asian_rates.cpp)
target_link_libraries(tests_asian_rates PRIVATE aadmc)
xva_apply_flags(tests_asian_rates)
add_test(NAME asian_rates COMMAND tests_asian_rates)

# Barreira de cambio (docs/conceitos/barreiras.md)
add_executable(tests_barrier tests/test_barrier.cpp)
target_link_libraries(tests_barrier PRIVATE aadmc)
xva_apply_flags(tests_barrier)
add_test(NAME barrier COMMAND tests_barrier)
set_tests_properties(barrier PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# Americana de cambio (docs/conceitos/americana.md)
add_executable(tests_american tests/test_american.cpp)
target_link_libraries(tests_american PRIVATE aadmc)
xva_apply_flags(tests_american)
add_test(NAME american COMMAND tests_american)
set_tests_properties(american PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# CDS de um nome (docs/conceitos/cds.md)
add_executable(tests_cds tests/test_cds.cpp)
target_link_libraries(tests_cds PRIVATE aadmc)
xva_apply_flags(tests_cds)
add_test(NAME cds COMMAND tests_cds)
set_tests_properties(cds PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# Lookback de cambio (docs/conceitos/lookback.md)
add_executable(tests_lookback tests/test_lookback.cpp)
target_link_libraries(tests_lookback PRIVATE aadmc)
xva_apply_flags(tests_lookback)
add_test(NAME lookback COMMAND tests_lookback)
set_tests_properties(lookback PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# Europeia, collar, spread e digital de cambio (docs/conceitos/opcoes_de_cambio.md)
add_executable(tests_fx_options tests/test_fx_options.cpp)
target_link_libraries(tests_fx_options PRIVATE aadmc)
xva_apply_flags(tests_fx_options)
add_test(NAME fx_options COMMAND tests_fx_options)
set_tests_properties(fx_options PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# Smile: vol por strike (docs/conceitos/smile.md)
add_executable(tests_smile tests/test_smile.cpp)
target_link_libraries(tests_smile PRIVATE aadmc)
xva_apply_flags(tests_smile)
add_test(NAME smile COMMAND tests_smile ${CMAKE_SOURCE_DIR}/data ${CMAKE_BINARY_DIR}/smile)

# SOFR diario e Term SOFR (docs/conceitos/taxas_flutuantes.md)
add_executable(tests_float tests/test_float.cpp)
target_link_libraries(tests_float PRIVATE aadmc)
xva_apply_flags(tests_float)
add_test(NAME float COMMAND tests_float)

# NDF asiatico e opcao sobre a media (docs/conceitos/asiaticas.md)
add_executable(tests_asian tests/test_asian.cpp)
target_link_libraries(tests_asian PRIVATE aadmc)
xva_apply_flags(tests_asian)
add_test(NAME asian COMMAND tests_asian)

# KVA: capital de contraparte e de CVA (docs/conceitos/kva.md)
add_executable(tests_kva tests/test_kva.cpp)
target_link_libraries(tests_kva PRIVATE aadmc)
xva_apply_flags(tests_kva)
add_test(NAME kva COMMAND tests_kva)

# MVA: custo da margem inicial postada (docs/conceitos/mva.md)
add_executable(tests_mva tests/test_mva.cpp)
target_link_libraries(tests_mva PRIVATE aadmc)
xva_apply_flags(tests_mva)
add_test(NAME mva COMMAND tests_mva)

# Perda no default do cliente e salto do dolar (docs/conceitos/salto_cambio_default.md, secao 8)
add_executable(tests_wrong_way tests/test_wrong_way.cpp)
target_link_libraries(tests_wrong_way PRIVATE aadmc)
xva_apply_flags(tests_wrong_way)
add_test(NAME wrong_way COMMAND tests_wrong_way)

add_executable(tests_extinguisher tests/test_extinguisher.cpp)
target_link_libraries(tests_extinguisher PRIVATE aadmc)
xva_apply_flags(tests_extinguisher)
add_test(NAME extinguisher COMMAND tests_extinguisher)

# Vol Hull-White no HJM generico (docs/conceitos/vol_hull_white.md)
add_app(demo_hull_white)
add_executable(tests_hull_white_vol tests/test_hull_white_vol.cpp)
target_link_libraries(tests_hull_white_vol PRIVATE aadmc)
xva_apply_flags(tests_hull_white_vol)
add_test(NAME hull_white_vol COMMAND tests_hull_white_vol)

# Calibracao das vols e correlacoes do HJM generico (docs/conceitos/calibracao_hjm.md)
add_app(calibrar_mercado)
add_executable(tests_hjm_calibration tests/test_hjm_calibration.cpp)
target_link_libraries(tests_hjm_calibration PRIVATE aadmc)
xva_apply_flags(tests_hjm_calibration)
add_test(NAME hjm_calibration COMMAND tests_hjm_calibration ${CMAKE_SOURCE_DIR}/data)

# Vol de cambio por prazo e moedas sem curva propria (docs/conceitos/moedas_sem_curva.md)
add_app(demo_moedas)
add_executable(tests_fx tests/test_fx.cpp)
target_link_libraries(tests_fx PRIVATE aadmc)
xva_apply_flags(tests_fx)
add_test(NAME fx COMMAND tests_fx ${CMAKE_SOURCE_DIR}/data)

# Swaps longos com curvas reais da B3 (tools/mercado_b3.py, tools/casos_swaps.py)
add_executable(tests_swaps tests/test_swaps.cpp)
target_link_libraries(tests_swaps PRIVATE aadmc)
xva_apply_flags(tests_swaps)
add_test(NAME swaps COMMAND tests_swaps ${CMAKE_SOURCE_DIR}/data)

# Fluxos, estresse e XVA por periodo (include/qf/xasset/views.hpp)
add_executable(tests_views tests/test_views.cpp)
target_link_libraries(tests_views PRIVATE aadmc)
xva_apply_flags(tests_views)
add_test(NAME views COMMAND tests_views ${CMAKE_SOURCE_DIR}/data)

# Exportacao em JSON e relatorio HTML: so com Python 3 instalado
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME xva_export COMMAND ${CMAKE_COMMAND} -DDEMO=$<TARGET_FILE:demo_generic_mc> -DPY=${Python3_EXECUTABLE}
             -DSCRIPT=${CMAKE_SOURCE_DIR}/tools/plot_xva.py -DOUT=${CMAKE_BINARY_DIR}/xva_export
             -P ${CMAKE_SOURCE_DIR}/cmake/xva_export_test.cmake)
    add_test(NAME benchmark COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/benchmark_resumo.py --rapido --exe $<TARGET_FILE:demo_generic_mc>)
    add_test(NAME xva_store COMMAND ${CMAKE_COMMAND} -DDEMO=$<TARGET_FILE:demo_carteiras> -DPY=${Python3_EXECUTABLE}
             -DSCRIPT=${CMAKE_SOURCE_DIR}/tools/xva_dashboards.py -DOUT=${CMAKE_BINARY_DIR}/xva_store
             -P ${CMAKE_SOURCE_DIR}/cmake/xva_store_test.cmake)
    # CSV -> SQLite: carga, recarga, recusa de dado que nao fecha, cotacoes e telas ao vivo
    add_test(NAME xva_db COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_xva_db.py
             $<TARGET_FILE:demo_carteiras> $<TARGET_FILE:demo_quote> ${CMAKE_BINARY_DIR}/xva_db)
    # Exposicao indireta a IBOV e S&P: conta, betas, estimador e servidor
    add_test(NAME bolsa COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_bolsa.py
             $<TARGET_FILE:demo_carteiras> ${CMAKE_BINARY_DIR}/bolsa)
    # DV01 por vertice: datas de cada curva e a conta refeita remontando a curva
    add_test(NAME vertices COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_vertices.py
             $<TARGET_FILE:demo_carteiras> ${CMAKE_BINARY_DIR}/vertices)
    # tools/vol_sofr.py: mede vol e correlacao que o proprio teste sorteou
    add_test(NAME vol_sofr COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_vol_sofr.py ${CMAKE_BINARY_DIR}/vol_sofr)
    # Pasta da carteira: contas independentes, validador, comparador, adapter de exemplo e lote
    add_test(NAME carteira COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_carteira.py
             $<TARGET_FILE:calcular_carteira> $<TARGET_FILE:comparar_referencia> $<TARGET_FILE:agrupar_carteira> ${CMAKE_BINARY_DIR}/carteira)
    # A mesma carteira em varios jobs, e varios netting sets num Monte Carlo so
    add_test(NAME carteira_jobs COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_carteira.py
             $<TARGET_FILE:calcular_carteira> $<TARGET_FILE:comparar_referencia> $<TARGET_FILE:agrupar_carteira> ${CMAKE_BINARY_DIR}/carteira_jobs --jobs)
    # Memoria de calculo em Excel de um netting set
    add_test(NAME memoria COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_memoria.py
             $<TARGET_FILE:demo_carteiras> $<TARGET_FILE:demo_memoria> ${CMAKE_BINARY_DIR}/memoria)
    # Fluxo de cotacao: Sales, trader, sigilo do FVA e curvas da ANBIMA
    add_test(NAME xva_quotes COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_xva_quotes.py
             $<TARGET_FILE:demo_quote> ${CMAKE_BINARY_DIR}/xva_quotes)
    # Fila de calculo: calculadoras em outro processo, quedas, repeticao e RabbitMQ (simulado)
    add_test(NAME fila COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_fila.py
             $<TARGET_FILE:demo_quote> ${CMAKE_BINARY_DIR}/fila)
    # A carteira inteira pela fila: jobs, agrupamento, quedas e RabbitMQ (simulado)
    add_test(NAME carteira_fila COMMAND ${Python3_EXECUTABLE} -X utf8 ${CMAKE_SOURCE_DIR}/tests/test_carteira_fila.py
             $<TARGET_FILE:calcular_carteira> $<TARGET_FILE:agrupar_carteira> ${CMAKE_BINARY_DIR}/carteira_fila)
    # CSA bilateral e unilateral: tela (so com o Node), servidor, motor e banco
    find_program(NODE_EXECUTABLE node)
    if(NODE_EXECUTABLE)
        add_test(NAME jump_view COMMAND ${NODE_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/jump_view.js)
    endif()
    add_test(NAME csa_fluxo COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_csa.py
             $<TARGET_FILE:demo_quote> ${CMAKE_BINARY_DIR}/csa_fluxo $<$<BOOL:${NODE_EXECUTABLE}>:${NODE_EXECUTABLE}>)
    # Commodity na cotacao: tela, servidor, motor e banco
    add_test(NAME cap_floor_fluxo COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_cap_floor.py
             $<TARGET_FILE:demo_quote> ${CMAKE_BINARY_DIR}/cap_floor_fluxo $<$<BOOL:${NODE_EXECUTABLE}>:${NODE_EXECUTABLE}>)
    add_test(NAME fx_options_fluxo COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_fx_options.py
             $<TARGET_FILE:demo_quote> ${CMAKE_BINARY_DIR}/fx_options_fluxo $<$<BOOL:${NODE_EXECUTABLE}>:${NODE_EXECUTABLE}>)
    add_test(NAME commodity_fluxo COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_commodity.py
             $<TARGET_FILE:demo_quote> ${CMAKE_BINARY_DIR}/commodity_fluxo $<$<BOOL:${NODE_EXECUTABLE}>:${NODE_EXECUTABLE}>)
    add_test(NAME cds_fluxo COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_cds.py
             $<TARGET_FILE:demo_quote> ${CMAKE_BINARY_DIR}/cds_fluxo $<$<BOOL:${NODE_EXECUTABLE}>:${NODE_EXECUTABLE}>)
    # Portal: menu, sessao e sigilo entre os perfis
    add_test(NAME xva_portal COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_xva_portal.py
             $<TARGET_FILE:demo_carteiras> $<TARGET_FILE:demo_quote> ${CMAKE_BINARY_DIR}/xva_portal)
endif()

# Reconciliação em t = 0 com as planilhas de referência (locais; pulado sem XVA_TEST_DIR)
if(EXISTS ${CMAKE_SOURCE_DIR}/tests/test_xva_ref.cpp)
    add_executable(tests_xva_ref tests/test_xva_ref.cpp)
    target_link_libraries(tests_xva_ref PRIVATE aadmc)
    xva_apply_flags(tests_xva_ref)
    add_test(NAME xva_ref COMMAND tests_xva_ref)
    set_tests_properties(xva_ref PROPERTIES SKIP_RETURN_CODE 77)
endif()

# As curvas da B3 nao vem no repositorio: py tools/mercado_b3.py 2026-12-23 e cmake de novo
if(NOT EXISTS ${CMAKE_SOURCE_DIR}/data/mercado_2026-12-23.txt)
    message(STATUS "Sem data/mercado_2026-12-23.txt: testes fx, hjm_calibration, swaps, views e xva_quotes desligados")
    foreach(t fx hjm_calibration swaps views xva_quotes)
        if(TEST ${t})
            set_tests_properties(${t} PROPERTIES DISABLED TRUE)
        endif()
    endforeach()
endif()
