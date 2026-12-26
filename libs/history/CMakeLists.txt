if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  cmake_minimum_required(VERSION 3.25)
  project(sbk_edge_history LANGUAGES C CXX)

  include(CTest)
  include(FetchContent)
  add_library(sbk_edge_build_options INTERFACE)
  target_compile_options(sbk_edge_build_options INTERFACE
    -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror)

  get_filename_component(repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
  file(READ "${repo}/dependencies.lock.json" SBK_EDGE_DEPENDENCY_LOCK)
  set(SBK_EDGE_SQLITE_ARCHIVE_DIR "${repo}/.cache/dependencies" CACHE PATH "Offline dependency archive directory")
  include("${repo}/cmake/SqliteArchiveDependency.cmake")
  add_subdirectory("${repo}/libs/domain" domain)
  include(telemetry_feed.cmake)
endif()

add_library(sbk_edge_history STATIC src/minute.cpp src/history_store.cpp src/retention.cpp)
target_include_directories(sbk_edge_history PUBLIC include)
target_compile_features(sbk_edge_history PUBLIC cxx_std_20)
target_link_libraries(sbk_edge_history PUBLIC sbk::edge::domain
  PRIVATE sbk::edge::sqlite_archive sbk_edge_build_options)
set_target_properties(sbk_edge_history PROPERTIES CXX_EXTENSIONS OFF)

if(BUILD_TESTING)
  add_executable(op01_history_test tests/history_test.cpp)
  target_link_libraries(op01_history_test PRIVATE sbk_edge_history sbk::edge::sqlite_archive sbk_edge_build_options)
  foreach(case IN ITEMS aggregate lifecycle wal_limits)
    add_test(NAME op01-history-${case} COMMAND op01_history_test ${case} "${CMAKE_CURRENT_BINARY_DIR}")
    set_tests_properties(op01-history-${case} PROPERTIES TIMEOUT 30 LABELS op01)
  endforeach()

  add_executable(op01_acceptance_test tests/op01_acceptance_test.cpp)
  target_link_libraries(op01_acceptance_test PRIVATE sbk_edge_history sbk::edge::sqlite_archive Threads::Threads
    sbk_edge_build_options)
  foreach(case IN ITEMS quality_and_gaps retention_age_pruning quota_full_and_recovery
      reboot_wal_and_concurrent_readers foreign_and_corrupt_fail_closed storage_benchmark)
    add_test(NAME op01-acceptance-${case} COMMAND op01_acceptance_test ${case} "${CMAKE_CURRENT_BINARY_DIR}")
    set_tests_properties(op01-acceptance-${case} PROPERTIES TIMEOUT 60 LABELS op01)
  endforeach()
endif()
