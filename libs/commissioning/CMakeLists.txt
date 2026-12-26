find_package(OpenSSL ${SBK_EDGE_OPENSSL_MIN_VERSION} REQUIRED COMPONENTS Crypto)
find_package(Threads REQUIRED)

add_library(sbk_edge_commissioning STATIC src/bounded_scanner.cpp src/commissioning_engine.cpp src/bus_owner_scan_adapter.cpp)
add_library(sbk::edge::commissioning ALIAS sbk_edge_commissioning)
target_include_directories(sbk_edge_commissioning PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(sbk_edge_commissioning PUBLIC cxx_std_20)
target_link_libraries(sbk_edge_commissioning
  PUBLIC sbk::edge::domain Threads::Threads
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto)
