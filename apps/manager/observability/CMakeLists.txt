cmake_minimum_required(VERSION 3.22)
project(sbk_edge_manager_observability_fixture LANGUAGES C CXX)
include(CTest)
find_package(Threads REQUIRED)

get_filename_component(repo "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_subdirectory("${repo}/libs/observability" "${CMAKE_CURRENT_BINARY_DIR}/observability")

add_library(sbk_edge_confirmed_event_projection STATIC confirmed_event_projection.cpp confirmed_observation_mailbox.cpp
    confirmed_journal_service.cpp config_apply_alarm_source.cpp)
target_include_directories(sbk_edge_confirmed_event_projection PUBLIC include
    PRIVATE "${repo}/apps/manager/include" "${repo}/libs/config/include" "${repo}/libs/storage/include"
        "${repo}/libs/domain/include" "${repo}/platform/include")
target_compile_features(sbk_edge_confirmed_event_projection PUBLIC cxx_std_20)
set_target_properties(sbk_edge_confirmed_event_projection PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(sbk_edge_confirmed_event_projection PUBLIC sbk_edge_observability Threads::Threads)
if(TARGET sbk_edge_build_options)
    target_link_libraries(sbk_edge_confirmed_event_projection PRIVATE sbk_edge_build_options)
endif()

if(TARGET sbk::edge::time)
    add_library(sbk_edge_journal_completion_observer STATIC journal_completion_observer.cpp journal_reset_participant.cpp
        journal_reset_lab.cpp)
    target_include_directories(sbk_edge_journal_completion_observer PUBLIC include)
    target_link_libraries(sbk_edge_journal_completion_observer PUBLIC sbk_edge_confirmed_event_projection
        sbk::edge::time sbk::edge::time_owner PRIVATE sbk_edge_build_options OpenSSL::Crypto)
    if(BUILD_TESTING)
        add_executable(op02_manager_utc_test tests/journal_utc_test.cpp)
        target_link_libraries(op02_manager_utc_test PRIVATE sbk_edge_journal_completion_observer sbk_edge_build_options)
        add_test(NAME op02-manager-utc COMMAND op02_manager_utc_test)
        set_tests_properties(op02-manager-utc PROPERTIES TIMEOUT 15 LABELS manager_config)
        add_executable(op02_manager_reset_test tests/journal_reset_test.cpp)
        target_link_libraries(op02_manager_reset_test PRIVATE sbk_edge_journal_completion_observer sbk_edge_build_options)
        add_test(NAME op02-manager-reset COMMAND op02_manager_reset_test)
        set_tests_properties(op02-manager-reset PROPERTIES TIMEOUT 15 LABELS manager_config)
    endif()
endif()

if(BUILD_TESTING)
    add_executable(op02_manager_projection_test tests/confirmed_event_projection_test.cpp)
    target_link_libraries(op02_manager_projection_test PRIVATE sbk_edge_confirmed_event_projection)
    if(TARGET sbk_edge_build_options)
        target_link_libraries(op02_manager_projection_test PRIVATE sbk_edge_build_options)
    endif()
    target_include_directories(op02_manager_projection_test PRIVATE "${repo}/apps/manager/include"
        "${repo}/libs/config/include" "${repo}/libs/storage/include" "${repo}/libs/domain/include"
        "${repo}/platform/include" "${repo}/libs/observability/tests")
    foreach(case IN ITEMS confirmation slot stop fence reopen mailbox service service_path service_alarm_version alarm_source alarm_projection)
        add_test(NAME op02-manager-${case} COMMAND op02_manager_projection_test ${case})
        set_tests_properties(op02-manager-${case} PROPERTIES TIMEOUT 15)
    endforeach()
endif()
