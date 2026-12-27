# Flags de otimização. O AAD vive de inlining (cada operador é uma função
# pequena), então Release com inlining agressivo faz muita diferença.
if(MSVC)
  # O CMake já põe /Ob2 no Release; trocamos por /Ob3 sem gerar o aviso D9025.
  string(REPLACE "/Ob2" "" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
endif()

function(xva_apply_flags target)
  if(MSVC)
    # /utf-8: comentários com acento.  /fp:precise (padrão): sem fast-math, para
    # que AAD x diferenças finitas batam até os últimos dígitos.
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8
      $<$<CONFIG:Release>:/O2 /Ob3 /arch:AVX2>)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra
      $<$<CONFIG:Release>:-O3 -march=native>)
  endif()
endfunction()
