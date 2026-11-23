add_library(sbk_edge_domain INTERFACE)
add_library(sbk::edge::domain ALIAS sbk_edge_domain)
target_include_directories(sbk_edge_domain INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(sbk_edge_domain INTERFACE cxx_std_20)
