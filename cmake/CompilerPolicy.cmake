# Run in directory scope before dependencies can enable C with a different
# default compiler. Preserve an explicit compiler; never rewrite an enabled one.
if(NOT CMAKE_C_COMPILER AND "$ENV{CC}" STREQUAL "" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  string(REPLACE "clang++" "clang" sbk_edge_matching_c "${CMAKE_CXX_COMPILER}")
  set(CMAKE_C_COMPILER "${sbk_edge_matching_c}" CACHE FILEPATH "C compiler matching the selected C++ compiler")
endif()
enable_language(C)
if(SBK_EDGE_ENABLE_THREAD_SANITIZER)
  string(REGEX MATCH "^[0-9]+" sbk_edge_c_major "${CMAKE_C_COMPILER_VERSION}")
  string(REGEX MATCH "^[0-9]+" sbk_edge_cxx_major "${CMAKE_CXX_COMPILER_VERSION}")
  if(NOT CMAKE_C_COMPILER_ID STREQUAL CMAKE_CXX_COMPILER_ID OR NOT sbk_edge_c_major STREQUAL sbk_edge_cxx_major)
    message(FATAL_ERROR "SBK_EDGE_TSAN_COMPILER_PAIR: C and C++ must use the same compiler family and major; use a fresh build directory with explicit compilers.")
  endif()
endif()
