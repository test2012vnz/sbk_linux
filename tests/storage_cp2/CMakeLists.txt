cmake_minimum_required(VERSION 3.25)
project(sbk_edge_storage_cp2 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(CTest)
include(FetchContent)
get_filename_component(repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
file(READ "${repo}/dependencies.lock.json" SBK_EDGE_DEPENDENCY_LOCK)
set(SBK_EDGE_SQLITE_ARCHIVE_DIR "${repo}/.cache/dependencies" CACHE PATH "Verified archive directory")
add_library(sbk_edge_build_options INTERFACE)
target_compile_options(sbk_edge_build_options INTERFACE -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror)
include("${repo}/cmake/SqliteArchiveDependency.cmake")
add_subdirectory("${repo}/libs/domain" domain)
include("${repo}/libs/history/telemetry_feed.cmake")
add_subdirectory("${repo}/libs/history" history)
include("${repo}/apps/manager/history_storage.cmake")
add_executable(sbk-edge-storage-cp2-test storage_cp2.cpp)
target_link_libraries(sbk-edge-storage-cp2-test PRIVATE sbk_edge_history_ingest sbk_edge_delivery_outbox
  sbk::edge::sqlite_archive sbk_edge_build_options)
add_test(NAME storage-feed COMMAND sbk-edge-storage-cp2-test)

# NB02: production outbox + dispatcher sources with only the mounted-volume gate replaced by a test double
# (a real ext4 block-device mount needs privileges; it is covered by the QEMU/HIL fixtures).
add_executable(sbk-edge-nb02-outbox-tests nb02_outbox_acceptance_test.cpp nb02_fake_storage_volume.cpp
  "${repo}/apps/connector/telemetry_outbox.cpp" "${repo}/apps/connector/outbox_retry_dispatcher.cpp")
target_include_directories(sbk-edge-nb02-outbox-tests PRIVATE "${repo}/apps/connector" "${repo}/platform/linux/include")
target_link_libraries(sbk-edge-nb02-outbox-tests PRIVATE sbk::edge::sqlite_archive Threads::Threads sbk_edge_build_options)
foreach(case IN ITEMS ack_ordering_and_mismatch duplicate_policy_and_capture_monotonic quota_full_drop_stats_and_recovery
    retry_exponential_backoff_and_rate_limit offline_reconnect_and_reboot_persistence control_command_isolation
    mount_change_and_concurrent_metrics_tsan)
  add_test(NAME nb02-outbox-${case} COMMAND sbk-edge-nb02-outbox-tests ${case} "${CMAKE_CURRENT_BINARY_DIR}")
  set_tests_properties(nb02-outbox-${case} PROPERTIES TIMEOUT 30 LABELS nb02)
endforeach()

# OP01 / Chặng 2A: HistoryIngest production (history_ingest.cpp) với HistoryStore, FeedPublisher/Receiver, EventJournal thật;
# chỉ cổng MountedStore được thay bằng test double như nb02.
add_executable(sbk-edge-op01-ingest-tests op01_ingest_retention_test.cpp nb02_fake_storage_volume.cpp
  "${repo}/apps/manager/history_ingest.cpp")
target_include_directories(sbk-edge-op01-ingest-tests PRIVATE "${repo}/apps/manager/include" "${repo}/platform/linux/include")
target_link_libraries(sbk-edge-op01-ingest-tests PRIVATE sbk_edge_history sbk_edge_history_feed sbk_edge_history_event_journal
  sbk::edge::sqlite_archive Threads::Threads sbk_edge_build_options)
foreach(case IN ITEMS invalid_policy_rejected quota_full_automatic_recovery_via_ingest scheduled_age_retention_via_ingest
    concurrent_status_and_shutdown_tsan)
  add_test(NAME op01-ingest-${case} COMMAND sbk-edge-op01-ingest-tests ${case} "${CMAKE_CURRENT_BINARY_DIR}")
  set_tests_properties(op01-ingest-${case} PROPERTIES TIMEOUT 60 LABELS "op01_ingest;op01")
endforeach()

option(SBK_EDGE_ENABLE_MQTT_DELIVERY "Build the Mosquitto delivery fixture" OFF)
if(SBK_EDGE_ENABLE_MQTT_DELIVERY)
  string(JSON json_url GET "${SBK_EDGE_DEPENDENCY_LOCK}" dependencies nlohmann_json url)
  string(JSON json_sha GET "${SBK_EDGE_DEPENDENCY_LOCK}" dependencies nlohmann_json sha256)
  string(JSON json_version GET "${SBK_EDGE_DEPENDENCY_LOCK}" dependencies nlohmann_json version)
  set(json_archive "nlohmann_json-${json_version}.tar.gz")
  if(EXISTS "${repo}/.cache/dependencies/${json_archive}")
    set(json_url "${repo}/.cache/dependencies/${json_archive}")
  endif()
  FetchContent_Declare(nlohmann_json URL "${json_url}" URL_HASH "SHA256=${json_sha}" DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(nlohmann_json)
  add_subdirectory("${repo}/libs/protocols/northbound" northbound)
  add_subdirectory("${repo}/libs/protocols/mqtt" mqtt)
  include("${repo}/apps/connector/mqtt_delivery.cmake")
  add_executable(sbk-edge-mqtt-delivery-test mqtt_delivery_test.cpp)
  target_link_libraries(sbk-edge-mqtt-delivery-test PRIVATE sbk_edge_build_options sbk_edge_mqtt_delivery sbk_edge_history_ingest)
endif()
