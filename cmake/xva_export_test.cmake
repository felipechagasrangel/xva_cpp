# ctest xva_export: exporta um relatorio e um cenario pequenos e gera o HTML.
# plot_xva.py confere os totais e os tamanhos dos vetores antes de gravar.
foreach(args
        "--csa;mta;--vega;--margin;2e6;--kva;0.1;--ead;addon;--paths;64;--bumps;2;--no-mta-study;--export;${OUT}/report.json"
        "--daily;--csa;mta;--years;2;--export-path;5;${OUT}/path.json")
    execute_process(COMMAND ${DEMO} ${args} RESULT_VARIABLE rc OUTPUT_QUIET)
    if(rc)
        message(FATAL_ERROR "demo falhou: ${args}")
    endif()
endforeach()
execute_process(COMMAND ${PY} ${SCRIPT} ${OUT}/report.json ${OUT}/path.json -o ${OUT}/report.html RESULT_VARIABLE rc)
if(rc)
    message(FATAL_ERROR "plot_xva.py falhou")
endif()
