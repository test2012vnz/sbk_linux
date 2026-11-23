add_executable(sbk-edge-runtime main.cpp)
target_link_libraries(sbk-edge-runtime PRIVATE
  sbk_edge_build_options sbk::edge::config nlohmann_json::nlohmann_json spdlog::spdlog)
target_compile_definitions(sbk-edge-runtime PRIVATE SBK_EDGE_VERSION="${PROJECT_VERSION}")
install(TARGETS sbk-edge-runtime RUNTIME DESTINATION bin COMPONENT Runtime)
