find_package(Threads REQUIRED)

add_library(sbk_edge_transport_scheduler STATIC src/transaction_scheduler.cpp)
add_library(sbk::edge::transport_scheduler ALIAS sbk_edge_transport_scheduler)
target_include_directories(sbk_edge_transport_scheduler PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_transport_scheduler PUBLIC sbk::edge::platform PRIVATE sbk_edge_build_options Threads::Threads)

add_executable(sbk-edge-transaction-scheduler-tests "${PROJECT_SOURCE_DIR}/tests/unit/transport/transaction_scheduler_test.cpp")
target_link_libraries(sbk-edge-transaction-scheduler-tests PRIVATE sbk_edge_build_options sbk::edge::transport_scheduler Threads::Threads)
add_test(NAME transaction-scheduler COMMAND sbk-edge-transaction-scheduler-tests)
set_tests_properties(transaction-scheduler PROPERTIES LABELS "concurrency" TIMEOUT 10)
