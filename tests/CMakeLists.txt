# gtest_discover_tests(... PROPERTIES LABELS "a;b") làm phẳng danh sách nên chỉ nhãn đầu được giữ. Helper này khai báo nhãn
# đầu cho discovery, rồi gắn lại đủ mọi nhãn cho từng ca đã phát hiện bằng file include sinh trong thư mục build (TEST_LIST).
#   sbk_edge_discover_gtest_labels(TARGET <target> TIMEOUT <giây> LABELS <nhãn1> [<nhãn2> ...])
function(sbk_edge_discover_gtest_labels)
  cmake_parse_arguments(ARG "" "TARGET;TIMEOUT" "LABELS" ${ARGN})
  if(NOT ARG_TARGET OR NOT ARG_TIMEOUT OR NOT ARG_LABELS)
    message(FATAL_ERROR "sbk_edge_discover_gtest_labels requires TARGET, TIMEOUT and LABELS")
  endif()
  list(GET ARG_LABELS 0 first_label)
  string(MAKE_C_IDENTIFIER "${ARG_TARGET}" target_id)
  set(list_var "sbk_edge_discovered_${target_id}")
  gtest_discover_tests(${ARG_TARGET} NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
    TEST_LIST ${list_var} PROPERTIES TIMEOUT ${ARG_TIMEOUT} LABELS ${first_label})
  list(JOIN ARG_LABELS ";" all_labels)
  set(labels_file "${CMAKE_CURRENT_BINARY_DIR}/${ARG_TARGET}-labels.cmake")
  file(WRITE "${labels_file}"
    "foreach(sbk_edge_case IN LISTS ${list_var})\n"
    "  set_tests_properties(\"\${sbk_edge_case}\" PROPERTIES LABELS \"${all_labels}\")\n"
    "endforeach()\n")
  set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${labels_file}")
endfunction()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME ota-qemu-boot-format COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/unit/update/qemu_uboot_lab_test.py")
add_test(NAME ota-rl09-cow-runner-guards COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/unit/update/rl09_cow_runner_test.py")
set_tests_properties(ota-rl09-cow-runner-guards PROPERTIES TIMEOUT 20 SKIP_RETURN_CODE 77 LABELS ota_boot_source)
add_test(NAME ota-qemu-mtd-modules COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/unit/update/qemu_mtd_modules_test.py")
add_test(NAME ota-qemu-gateway-runtime COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/unit/update/qemu_gateway_runtime_test.py")
set_tests_properties(ota-qemu-gateway-runtime PROPERTIES TIMEOUT 15 LABELS ota_boot_source)
set_tests_properties(ota-qemu-boot-format ota-qemu-mtd-modules PROPERTIES TIMEOUT 15 LABELS ota_boot_source)
add_test(NAME service-health-contract COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/service_health_test.py")
set_tests_properties(service-health-contract PROPERTIES TIMEOUT 20 LABELS manager_polling)
add_test(NAME gateway-provisioning-files COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/provisioning_test.py")
set_tests_properties(gateway-provisioning-files PROPERTIES TIMEOUT 20 SKIP_RETURN_CODE 77 LABELS service_permissions)
add_test(NAME gateway-service-credentials COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/service_credentials_test.py")
set_tests_properties(gateway-service-credentials PROPERTIES TIMEOUT 20 SKIP_RETURN_CODE 77 LABELS service_permissions)
add_test(NAME p3-production-launcher-validation COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/production_launcher_test.py")
set_tests_properties(p3-production-launcher-validation PROPERTIES TIMEOUT 20 LABELS service_permissions)
add_test(NAME supervisor-startup-maintenance COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/supervisor_startup_test.py")
set_tests_properties(supervisor-startup-maintenance PROPERTIES TIMEOUT 20 LABELS manager_polling)
add_test(NAME supervisor-process-evidence COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/supervisor_process_test.py")
if(NOT CMAKE_CROSSCOMPILING AND TARGET sbk-edge-runtime-service AND TARGET sbk-edge-ipc-lab)
  add_test(NAME runtime-ota-maintenance-process COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/runtime_ota_maintenance_test.py"
    "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
    "${PROJECT_SOURCE_DIR}/configs/lab/lab-1rs485-1eth.hardware.json"
    "${PROJECT_SOURCE_DIR}/configs/device-profiles/eh12-emu-v1.json"
    "${PROJECT_SOURCE_DIR}/packaging/service/sbk-edge-supervisor.py")
  set_tests_properties(runtime-ota-maintenance-process PROPERTIES TIMEOUT 85 SKIP_RETURN_CODE 77 LABELS ota)
endif()
set_tests_properties(supervisor-process-evidence PROPERTIES TIMEOUT 20 SKIP_RETURN_CODE 77 LABELS ota_runtime_sources)
add_test(NAME supervisor-config-cow-job COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/supervisor_cow_job_test.py")
set_tests_properties(supervisor-config-cow-job PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 LABELS ota_runtime_sources)
add_test(NAME startup-reset-review-process COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/startup_reset_review_test.py")
set_tests_properties(startup-reset-review-process PROPERTIES TIMEOUT 40 LABELS manager_polling)
include(GoogleTest)
add_executable(sbk-edge-config-branch-factory-lab lab/config_branch_factory_lab.cpp)
  add_executable(sbk-edge-config-branch-observer-lab lab/config_branch_observer_lab.cpp)
  target_link_libraries(sbk-edge-config-branch-observer-lab PRIVATE sbk_edge_build_options sbk::edge::config_branch_activation
    sbk::edge::platform_linux nlohmann_json::nlohmann_json)
target_link_libraries(sbk-edge-config-branch-factory-lab PRIVATE sbk_edge_build_options sbk::edge::storage
  sbk::edge::config sbk::edge::platform_linux nlohmann_json::nlohmann_json OpenSSL::Crypto)
add_executable(sbk-edge-root-job-record-tests unit/update/root_job_records_test.cpp)
target_include_directories(sbk-edge-root-job-record-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-root-job-record-tests PRIVATE sbk_edge_build_options sbk::edge::root_job_records
  sbk::edge::platform_linux nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
gtest_discover_tests(sbk-edge-root-job-record-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30 LABELS root_job)
add_executable(sbk-edge-config-branch-publication-tests unit/update/config_branch_publication_test.cpp)
target_include_directories(sbk-edge-config-branch-publication-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-config-branch-publication-tests PRIVATE sbk_edge_build_options sbk::edge::config_branch_publication
  sbk::edge::root_job_broker sbk::edge::platform_linux nlohmann_json::nlohmann_json GTest::gtest_main)
gtest_discover_tests(sbk-edge-config-branch-publication-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 25 LABELS config_branch)
add_executable(sbk-edge-config-branch-bootstrap-tests unit/manager/config_branch_bootstrap_test.cpp)
target_include_directories(sbk-edge-config-branch-bootstrap-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-config-branch-bootstrap-tests PRIVATE sbk_edge_build_options sbk::edge::config_branch_bootstrap
  nlohmann_json::nlohmann_json GTest::gtest_main)
gtest_discover_tests(sbk-edge-config-branch-bootstrap-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 20 LABELS config_branch)
add_executable(sbk-edge-config-branch-selection-tests unit/storage/config_branch_selection_test.cpp)
target_include_directories(sbk-edge-config-branch-selection-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-config-branch-selection-tests PRIVATE sbk_edge_build_options sbk::edge::storage
  sbk::edge::platform_linux nlohmann_json::nlohmann_json GTest::gtest_main)
gtest_discover_tests(sbk-edge-config-branch-selection-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 20 LABELS config_branch)
add_executable(sbk-edge-config-branch-registry-tests unit/storage/config_branch_registry_test.cpp)
target_include_directories(sbk-edge-config-branch-registry-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_compile_definitions(sbk-edge-config-branch-registry-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
target_link_libraries(sbk-edge-config-branch-registry-tests PRIVATE sbk_edge_build_options sbk::edge::storage
  sbk::edge::platform_linux nlohmann_json::nlohmann_json GTest::gtest_main)
gtest_discover_tests(sbk-edge-config-branch-registry-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 20 LABELS config_branch)
add_executable(sbk-edge-config-branch-tests unit/storage/config_branch_test.cpp)
target_link_libraries(sbk-edge-config-branch-tests PRIVATE sbk_edge_build_options sbk::edge::storage
  nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-config-branch-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-config-branch-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS config_branch)
add_executable(sbk-edge-startup-metadata-tests unit/config/startup_metadata_test.cpp)
target_link_libraries(sbk-edge-startup-metadata-tests PRIVATE sbk_edge_build_options sbk::edge::config GTest::gtest_main)
gtest_discover_tests(sbk-edge-startup-metadata-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS startup_metadata)
add_executable(sbk-edge-time-owner-tests unit/manager/time_owner_test.cpp)
target_include_directories(sbk-edge-time-owner-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-time-owner-tests PRIVATE sbk_edge_build_options sbk::edge::time_owner
  sbk::edge::platform_linux nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-time-owner-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
sbk_edge_discover_gtest_labels(TARGET sbk-edge-time-owner-tests TIMEOUT 30 LABELS time_policy_worker concurrency)

add_executable(sbk-edge-time-policy-store-tests unit/manager/time_policy_store_test.cpp)
target_include_directories(sbk-edge-time-policy-store-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-time-policy-store-tests PRIVATE sbk_edge_build_options sbk::edge::time_policy_store
  sbk::edge::platform_linux nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-time-policy-store-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-time-policy-store-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS time_policy_store)

if(TARGET sbk_edge_update_manager_catalog)
  add_executable(sbk-edge-storage-source-tests unit/update/source_catalog_test.cpp unit/update/installed_catalog_test.cpp)
  target_include_directories(sbk-edge-storage-source-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
  target_link_libraries(sbk-edge-storage-source-tests PRIVATE sbk_edge_build_options sbk::edge::update_source_catalog
    sbk::edge::platform_linux nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator GTest::gtest_main)
  target_compile_definitions(sbk-edge-storage-source-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
  gtest_discover_tests(sbk-edge-storage-source-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS storage_sources)
  add_test(NAME time-policy-process COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/time_policy_process_test.py"
    "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-update-lab>")
  set_tests_properties(time-policy-process PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 77 LABELS time_policy_worker)
  add_executable(sbk-edge-manager-catalog-reader-tests unit/update/manager_catalog_test.cpp)
  target_include_directories(sbk-edge-manager-catalog-reader-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
  target_link_libraries(sbk-edge-manager-catalog-reader-tests PRIVATE sbk_edge_build_options sbk::edge::update_manager_catalog sbk::edge::ipc_transport GTest::gtest_main)
  gtest_discover_tests(sbk-edge-manager-catalog-reader-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS config_catalog)
  add_test(NAME manager-catalog-process COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/manager_catalog_test.py"
    "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-update-lab>")
  set_tests_properties(manager-catalog-process PROPERTIES TIMEOUT 70 SKIP_RETURN_CODE 77 LABELS config_catalog)
  if(TARGET sbk-edge-connector)
    add_test(NAME archive-catalog-process COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/archive_catalog_process_test.py"
      "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-update-lab>" "$<TARGET_FILE:sbk-edge-connector>")
    set_tests_properties(archive-catalog-process PROPERTIES TIMEOUT 70 SKIP_RETURN_CODE 77 LABELS archive_catalog)
  endif()
endif()
add_executable(sbk-edge-config-catalog-ipc-tests unit/manager/config_catalog_ipc_test.cpp)
add_executable(sbk-edge-time-policy-catalog-ipc-tests unit/manager/time_policy_catalog_ipc_test.cpp)
target_include_directories(sbk-edge-time-policy-catalog-ipc-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-time-policy-catalog-ipc-tests PRIVATE sbk_edge_build_options sbk::edge::config_catalog_ipc
  sbk::edge::config_ipc_adapter GTest::gtest_main nlohmann_json::nlohmann_json)
target_compile_definitions(sbk-edge-time-policy-catalog-ipc-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
sbk_edge_discover_gtest_labels(TARGET sbk-edge-time-policy-catalog-ipc-tests TIMEOUT 30 LABELS config_catalog concurrency)
target_include_directories(sbk-edge-config-catalog-ipc-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${CMAKE_CURRENT_SOURCE_DIR}/unit/manager")
target_link_libraries(sbk-edge-config-catalog-ipc-tests PRIVATE sbk_edge_build_options sbk::edge::config_catalog_ipc sbk::edge::config_ipc_adapter GTest::gtest_main nlohmann_json::nlohmann_json)
target_compile_definitions(sbk-edge-config-catalog-ipc-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-config-catalog-ipc-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 20 LABELS config_catalog)
add_executable(sbk-edge-config-catalog-tests unit/storage/config_catalog_test.cpp)
target_link_libraries(sbk-edge-config-catalog-tests PRIVATE sbk_edge_build_options sbk::edge::storage GTest::gtest_main)
gtest_discover_tests(sbk-edge-config-catalog-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS config_catalog)
add_executable(sbk-edge-ota-verifier-fixture lab/release_verifier_fixture.cpp)
# Synthetic child is intentionally unsanitized to honor sandbox address limits.
target_link_libraries(sbk-edge-ota-verifier-fixture PRIVATE nlohmann_json::nlohmann_json OpenSSL::Crypto)
add_executable(sbk-edge-ota-verifier-tests unit/update/release_verifier_test.cpp)
target_include_directories(sbk-edge-ota-verifier-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-ota-verifier-tests PRIVATE sbk_edge_build_options sbk::edge::update_verifier GTest::gtest_main OpenSSL::Crypto Threads::Threads)
target_compile_definitions(sbk-edge-ota-verifier-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}"
  SBK_EDGE_VERIFIER_FIXTURE="$<TARGET_FILE:sbk-edge-ota-verifier-fixture>" SBK_EDGE_VERIFIER_SANDBOX="$<TARGET_FILE:sbk-edge-ota-reader-sandbox>")
add_dependencies(sbk-edge-ota-verifier-tests sbk-edge-ota-verifier-fixture sbk-edge-ota-reader-sandbox)
gtest_discover_tests(sbk-edge-ota-verifier-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 20 LABELS ota_verifier)
add_executable(sbk-edge-release-verify-probe lab/release_verify_probe.cpp)
target_link_libraries(sbk-edge-release-verify-probe PRIVATE sbk_edge_build_options sbk::edge::update_verifier
  sbk::edge::update_source_catalog sbk::edge::platform nlohmann_json::nlohmann_json)
add_dependencies(sbk-edge-release-verify-probe sbk-edge-ota-reader-sandbox)
add_executable(sbk-edge-ota-staging-tests unit/update/ota_staging_test.cpp)
add_executable(sbk-edge-deployment-catalog-tests unit/update/deployment_catalog_test.cpp)
target_link_libraries(sbk-edge-deployment-catalog-tests PRIVATE sbk_edge_build_options sbk::edge::update_release
  nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator GTest::gtest_main)
target_compile_definitions(sbk-edge-deployment-catalog-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-deployment-catalog-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS ota_deployment)
add_executable(sbk-edge-release-files-tests unit/update/release_files_test.cpp)
target_include_directories(sbk-edge-release-files-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-release-files-tests PRIVATE sbk_edge_build_options sbk::edge::release_files
  nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
target_compile_definitions(sbk-edge-release-files-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}"
  SBK_EDGE_VERIFIER_FIXTURE="$<TARGET_FILE:sbk-edge-ota-verifier-fixture>" SBK_EDGE_VERIFIER_SANDBOX="$<TARGET_FILE:sbk-edge-ota-reader-sandbox>")
add_dependencies(sbk-edge-release-files-tests sbk-edge-ota-verifier-fixture sbk-edge-ota-reader-sandbox)
if(TARGET sbk_edge_update_source_catalog)
  target_compile_definitions(sbk-edge-release-files-tests PRIVATE SBK_EDGE_TEST_INSTALLED_REFERENCE_PUBLICATION)
  target_include_directories(sbk-edge-release-files-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/lab" "${PROJECT_SOURCE_DIR}/tools/ota")
  target_link_libraries(sbk-edge-release-files-tests PRIVATE sbk::edge::update_source_catalog sbk::edge::config_branch_activation
    sbk::edge::update_confirmation_channel)
endif()
gtest_discover_tests(sbk-edge-release-files-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 20 LABELS ota_release_files)
add_executable(sbk-edge-installed-release-probe lab/installed_release_probe.cpp)
add_executable(sbk-edge-ota-stage-probe lab/ota_stage_probe.cpp)
target_link_libraries(sbk-edge-ota-stage-probe PRIVATE sbk_edge_build_options sbk::edge::update_staging sbk::edge::platform_linux)
target_link_libraries(sbk-edge-installed-release-probe PRIVATE sbk_edge_build_options sbk::edge::release_files
  sbk::edge::platform nlohmann_json::nlohmann_json)
add_dependencies(sbk-edge-installed-release-probe sbk-edge-ota-reader-sandbox)
add_executable(sbk-edge-runtime-sources-tests unit/update/runtime_sources_test.cpp)
target_include_directories(sbk-edge-runtime-sources-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-runtime-sources-tests PRIVATE sbk_edge_build_options sbk::edge::release_files OpenSSL::Crypto GTest::gtest_main)
gtest_discover_tests(sbk-edge-runtime-sources-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 20 LABELS ota_runtime_sources)
add_executable(sbk-edge-boot-source-tests unit/update/boot_source_test.cpp unit/update/emmc_slot_image_test.cpp)
target_include_directories(sbk-edge-boot-source-tests PRIVATE "${PROJECT_SOURCE_DIR}/platform/linux/src")
target_link_libraries(sbk-edge-boot-source-tests PRIVATE sbk_edge_build_options sbk::edge::linux_boot GTest::gtest_main)
gtest_discover_tests(sbk-edge-boot-source-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 20 LABELS ota_boot_source)
add_executable(sbk-edge-boot-source-probe lab/boot_source_probe.cpp)
target_link_libraries(sbk-edge-boot-source-probe PRIVATE sbk_edge_build_options sbk::edge::linux_boot nlohmann_json::nlohmann_json)
add_executable(sbk-edge-boot-handler-lab lab/boot_handler_lab.cpp)
target_link_libraries(sbk-edge-boot-handler-lab PRIVATE sbk_edge_build_options sbk::edge::linux_boot nlohmann_json::nlohmann_json)
add_executable(sbk-edge-rauc-process-lab lab/rauc_process_lab.cpp)
target_link_libraries(sbk-edge-rauc-process-lab PRIVATE sbk_edge_build_options)
  add_executable(sbk-edge-boot-effect-lab lab/boot_effect_lab.cpp "${PROJECT_SOURCE_DIR}/tools/ota/fw-env-lab-guard.c")
  target_include_directories(sbk-edge-boot-effect-lab PRIVATE "${PROJECT_SOURCE_DIR}/tools/ota")
  target_link_libraries(sbk-edge-boot-effect-lab PRIVATE sbk_edge_build_options sbk::edge::linux_boot nlohmann_json::nlohmann_json OpenSSL::Crypto)
  add_executable(sbk-edge-boot-effect-tests unit/update/boot_effect_clock_test.cpp unit/update/boot_effect_record_test.cpp unit/update/rauc_effect_peer_test.cpp "${PROJECT_SOURCE_DIR}/tools/ota/fw-env-lab-guard.c")
  target_include_directories(sbk-edge-boot-effect-tests PRIVATE "${PROJECT_SOURCE_DIR}/tools/ota" "${CMAKE_CURRENT_SOURCE_DIR}/lab")
  target_link_libraries(sbk-edge-boot-effect-tests PRIVATE OpenSSL::Crypto nlohmann_json::nlohmann_json GTest::gtest_main)
  gtest_discover_tests(sbk-edge-boot-effect-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10 LABELS ota_boot_source)
  add_executable(sbk-edge-rauc-effect-lab lab/rauc_effect_lab.cpp)
  target_include_directories(sbk-edge-rauc-effect-lab PRIVATE "${PROJECT_SOURCE_DIR}/tools/ota")
  target_link_libraries(sbk-edge-rauc-effect-lab PRIVATE sbk_edge_build_options sbk::edge::linux_boot nlohmann_json::nlohmann_json OpenSSL::Crypto)
  add_executable(sbk-edge-rauc-boot-client-lab lab/rauc_boot_client_lab.cpp)
  target_link_libraries(sbk-edge-rauc-boot-client-lab PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json)
  add_executable(sbk-edge-rauc-guard-process-lab lab/rauc_guard_process_lab.cpp)
  target_link_libraries(sbk-edge-rauc-guard-process-lab PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json)
  add_executable(sbk-edge-rauc-install-lab lab/rauc_install_lab.cpp)
  target_include_directories(sbk-edge-rauc-install-lab PRIVATE "${PROJECT_SOURCE_DIR}/tools/ota")
  target_link_libraries(sbk-edge-rauc-install-lab PRIVATE sbk_edge_build_options sbk::edge::linux_boot sbk::edge::update_confirmation_channel
    sbk::edge::config_branch_activation sbk::edge::update_source_catalog nlohmann_json::nlohmann_json OpenSSL::Crypto)
  function(sbk_edge_add_rauc_trial target)
    add_executable(${target} lab/rauc_trial_lab.cpp lab/rauc_root_reader_note.cpp)
    target_compile_definitions(${target} PRIVATE SBK_EDGE_LAB_INSTALL_GENERATION_READERS)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/tools/ota")
    target_link_libraries(${target} PRIVATE sbk_edge_build_options sbk::edge::linux_boot sbk::edge::update_confirmation_channel sbk::edge::config_branch_activation nlohmann_json::nlohmann_json OpenSSL::Crypto)
  endfunction()
  function(sbk_edge_add_rauc_health_owner target)
    add_executable(${target} lab/rauc_health_owner_lab.cpp lab/rauc_root_reader_note.cpp)
    target_compile_definitions(${target} PRIVATE SBK_EDGE_LAB_INSTALL_GENERATION_READERS)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/tools/ota")
    target_link_libraries(${target} PRIVATE sbk_edge_build_options sbk::edge::linux_boot
      sbk::edge::update_source_catalog sbk::edge::update_confirmation_channel sbk::edge::config nlohmann_json::nlohmann_json OpenSSL::Crypto)
  endfunction()
  sbk_edge_add_rauc_trial(sbk-edge-rauc-trial-lab)
  sbk_edge_add_rauc_health_owner(sbk-edge-rauc-health-owner-lab)
  sbk_edge_add_rauc_trial(sbk-edge-rauc-trial-dispatch-v2-lab)
  sbk_edge_add_rauc_health_owner(sbk-edge-rauc-health-owner-dispatch-v2-lab)
  target_compile_definitions(sbk-edge-rauc-trial-dispatch-v2-lab PRIVATE SBK_EDGE_LAB_ACTIVATION_DISPATCH_V2)
  target_link_libraries(sbk-edge-rauc-trial-dispatch-v2-lab PRIVATE sbk::edge::update_source_catalog sbk::edge::config_branch_bootstrap)
  target_compile_definitions(sbk-edge-rauc-health-owner-dispatch-v2-lab PRIVATE
    SBK_EDGE_LAB_ACTIVATION_DISPATCH_V2 SBK_EDGE_LAB_FIXED_HEALTH)
  add_executable(sbk-edge-health-window-reader-lab lab/rauc_health_window_reader_lab.cpp lab/rauc_root_reader_note.cpp)
  target_compile_definitions(sbk-edge-health-window-reader-lab PRIVATE
    SBK_EDGE_LAB_INSTALL_GENERATION_READERS SBK_EDGE_LAB_FIXED_HEALTH SBK_EDGE_LAB_HEALTH_WINDOW_READERS)
  target_include_directories(sbk-edge-health-window-reader-lab PRIVATE "${PROJECT_SOURCE_DIR}/tools/ota")
  target_link_libraries(sbk-edge-health-window-reader-lab PRIVATE sbk_edge_build_options sbk::edge::linux_boot
    sbk::edge::config_branch_activation sbk::edge::update_confirmation_channel nlohmann_json::nlohmann_json OpenSSL::Crypto)
  target_link_libraries(sbk-edge-rauc-health-owner-dispatch-v2-lab PRIVATE sbk::edge::config_branch_activation)
  sbk_edge_add_rauc_health_owner(sbk-edge-rauc-health-owner-window-lab)
  target_compile_definitions(sbk-edge-rauc-health-owner-window-lab PRIVATE
    SBK_EDGE_LAB_ACTIVATION_DISPATCH_V2 SBK_EDGE_LAB_FIXED_HEALTH SBK_EDGE_LAB_HEALTH_WINDOW_READERS SBK_EDGE_LAB_LINEAGE_V3_READER)
  target_link_libraries(sbk-edge-rauc-health-owner-window-lab PRIVATE sbk::edge::config_branch_activation)
  add_test(NAME ota-rauc-health-window-owner-contract COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/rauc_health_owner_contract_test.py" "$<TARGET_FILE:sbk-edge-rauc-health-owner-window-lab>")
  set_tests_properties(ota-rauc-health-window-owner-contract PROPERTIES TIMEOUT 30 LABELS ota_root_reader)
  add_test(NAME ota-rauc-health-owner-contract COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/rauc_health_owner_contract_test.py" "$<TARGET_FILE:sbk-edge-rauc-health-owner-lab>")
  add_test(NAME ota-rauc-fixed-health-owner-contract COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/rauc_health_owner_contract_test.py" "$<TARGET_FILE:sbk-edge-rauc-health-owner-dispatch-v2-lab>")
  add_test(NAME ota-rauc-activation-variants-contract COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/rauc_activation_variants_test.py"
    "$<TARGET_FILE:sbk-edge-rauc-trial-lab>" "$<TARGET_FILE:sbk-edge-rauc-health-owner-lab>"
    "$<TARGET_FILE:sbk-edge-rauc-trial-dispatch-v2-lab>" "$<TARGET_FILE:sbk-edge-rauc-health-owner-dispatch-v2-lab>")
  set_tests_properties(ota-rauc-activation-variants-contract PROPERTIES TIMEOUT 120 LABELS ota_root_reader)
  add_test(NAME ota-generation-lab-policy COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/unit/update/qemu_generation_lab_test.py")
  set_tests_properties(ota-generation-lab-policy PROPERTIES TIMEOUT 30 LABELS ota_root_reader)
  add_test(NAME ota-legacy-recovery-bootstrap COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/unit/update/qemu_legacy_recovery_test.py")
  set_tests_properties(ota-legacy-recovery-bootstrap PROPERTIES TIMEOUT 30 LABELS ota_root_reader)
  add_test(NAME ota-preconfirm-recovery-policy COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/unit/update/qemu_preconfirm_recovery_test.py")
  set_tests_properties(ota-preconfirm-recovery-policy PROPERTIES TIMEOUT 30 LABELS ota_root_reader)
  add_test(NAME ota-frozen-harness-policy COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/unit/update/qemu_frozen_harness_test.py")
  set_tests_properties(ota-frozen-harness-policy PROPERTIES TIMEOUT 30 LABELS ota_root_reader)
  add_executable(sbk-edge-rauc-limited-reader-lab lab/rauc_health_owner_lab.cpp lab/rauc_root_reader_note.cpp)
  target_compile_definitions(sbk-edge-rauc-limited-reader-lab PRIVATE SBK_EDGE_LAB_LIMITED_ROOT_READERS=1)
  target_include_directories(sbk-edge-rauc-limited-reader-lab PRIVATE "${PROJECT_SOURCE_DIR}/tools/ota")
  target_link_libraries(sbk-edge-rauc-limited-reader-lab PRIVATE sbk_edge_build_options sbk::edge::linux_boot
    sbk::edge::update_source_catalog sbk::edge::update_confirmation_channel sbk::edge::config nlohmann_json::nlohmann_json OpenSSL::Crypto)
  add_test(NAME ota-root-limited-reader-contract COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/rauc_health_owner_contract_test.py" "$<TARGET_FILE:sbk-edge-rauc-limited-reader-lab>")
  set_tests_properties(ota-root-limited-reader-contract PROPERTIES TIMEOUT 30 LABELS ota_root_reader)
  set_tests_properties(ota-rauc-health-owner-contract PROPERTIES TIMEOUT 30 LABELS "ota_confirmation_scope;ota_root_reader")
  add_test(NAME ota-root-journal-reader-files COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/unit/update/root_journal_reader_test.py")
  set_tests_properties(ota-root-journal-reader-files PROPERTIES TIMEOUT 20 LABELS ota_root_reader)
  add_test(NAME ota-root-reader-gate-observations COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/unit/update/qemu_root_reader_gate_test.py")
  set_tests_properties(ota-root-reader-gate-observations PROPERTIES TIMEOUT 15 LABELS ota_root_reader)
  add_test(NAME ota-candidate-reader-gate-observations COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/unit/update/qemu_candidate_reader_gate_test.py")
  set_tests_properties(ota-candidate-reader-gate-observations PROPERTIES TIMEOUT 15 LABELS ota_candidate_reader)
  add_executable(sbk-edge-root-journal-reader-tests unit/update/root_journal_reader_test.cpp)
  target_include_directories(sbk-edge-root-journal-reader-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/lab")
  target_link_libraries(sbk-edge-root-journal-reader-tests PRIVATE sbk_edge_build_options
    sbk::edge::update_confirmation_channel sbk::edge::platform_linux nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
  gtest_discover_tests(sbk-edge-root-journal-reader-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
    PROPERTIES TIMEOUT 15 LABELS ota_root_reader)
  add_executable(sbk-edge-root-reader-source-tests
    unit/update/root_reader_source_test.cpp unit/update/rauc_install_record_test.cpp
    unit/update/rauc_prepare_target_test.cpp lab/rauc_root_reader_note.cpp)
  target_compile_definitions(sbk-edge-root-reader-source-tests PRIVATE SBK_EDGE_LAB_INSTALL_GENERATION_READERS SBK_EDGE_LAB_DISPATCH_CAPACITY_TEST_NOTE)
  target_compile_definitions(sbk-edge-root-reader-source-tests PRIVATE
    SBK_EDGE_HEALTH_WINDOW_READER_PATH="$<TARGET_FILE:sbk-edge-health-window-reader-lab>")
  add_dependencies(sbk-edge-root-reader-source-tests sbk-edge-health-window-reader-lab)
  target_include_directories(sbk-edge-root-reader-source-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/lab" "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${PROJECT_SOURCE_DIR}/tools/ota")
  target_link_libraries(sbk-edge-root-reader-source-tests PRIVATE sbk_edge_build_options sbk::edge::linux_boot
    sbk::edge::update_confirmation_channel sbk::edge::config_branch_activation sbk::edge::root_job_records
    sbk::edge::update_source_catalog sbk::edge::config_branch_bootstrap nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
  gtest_discover_tests(sbk-edge-root-reader-source-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
    PROPERTIES TIMEOUT 180 LABELS ota_root_reader)
  target_sources(sbk-edge-boot-effect-tests PRIVATE unit/update/rauc_install_policy_test.cpp)
  add_executable(sbk-edge-candidate-reader-tests unit/update/candidate_reader_test.cpp)
  target_include_directories(sbk-edge-candidate-reader-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/lab" "${PROJECT_SOURCE_DIR}/tools/ota")
  target_link_libraries(sbk-edge-candidate-reader-tests PRIVATE sbk_edge_build_options sbk::edge::linux_boot
    sbk::edge::update_confirmation_channel nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
  gtest_discover_tests(sbk-edge-candidate-reader-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
    PROPERTIES TIMEOUT 15 LABELS ota_candidate_reader)
  add_executable(sbk-edge-rauc-confirmation-scope-tests unit/update/rauc_confirmation_scope_test.cpp)
  target_include_directories(sbk-edge-rauc-confirmation-scope-tests PRIVATE "${PROJECT_SOURCE_DIR}/tools/ota" "${CMAKE_CURRENT_SOURCE_DIR}/lab")
  target_link_libraries(sbk-edge-rauc-confirmation-scope-tests PRIVATE sbk_edge_build_options sbk::edge::linux_boot
    sbk::edge::update_confirmation_channel nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
  gtest_discover_tests(sbk-edge-rauc-confirmation-scope-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
    PROPERTIES TIMEOUT 15 LABELS ota_confirmation_scope)
  add_executable(sbk-edge-rauc-health-retention-tests unit/update/rauc_health_retention_test.cpp)
  target_include_directories(sbk-edge-rauc-health-retention-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/lab")
  target_link_libraries(sbk-edge-rauc-health-retention-tests PRIVATE sbk_edge_build_options
    sbk::edge::update_confirmation_channel nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
  gtest_discover_tests(sbk-edge-rauc-health-retention-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
    PROPERTIES TIMEOUT 60 LABELS ota_confirmation_retention)
  foreach(confirmation_record_target IN ITEMS sbk-edge-boot-effect-tests sbk-edge-boot-effect-lab
      sbk-edge-rauc-effect-lab sbk-edge-rauc-install-lab sbk-edge-rauc-trial-lab
      sbk-edge-rauc-boot-client-lab sbk-edge-rauc-guard-process-lab)
    target_link_libraries(${confirmation_record_target} PRIVATE sbk::edge::update_confirmation_channel)
  endforeach()
  add_test(NAME ota-rauc-install-contract COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/rauc_install_contract_test.py" "$<TARGET_FILE:sbk-edge-rauc-install-lab>" "$<TARGET_FILE:sbk-edge-rauc-trial-lab>")
  set_tests_properties(ota-rauc-install-contract PROPERTIES TIMEOUT 15 LABELS ota_boot_source)
  add_test(NAME ota-rauc-effect-contract COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/rauc_effect_contract_test.py"
    "$<TARGET_FILE:sbk-edge-rauc-boot-client-lab>" "$<TARGET_FILE:sbk-edge-rauc-guard-process-lab>" "$<TARGET_FILE:sbk-edge-rauc-effect-lab>" "$<TARGET_FILE:sbk-edge-boot-effect-lab>")
  set_tests_properties(ota-rauc-effect-contract PROPERTIES TIMEOUT 20 LABELS ota_boot_source)
add_test(NAME ota-boot-handler-contract COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/boot_handler_test.py"
  "$<TARGET_FILE:sbk-edge-boot-handler-lab>" "$<TARGET_FILE:sbk-edge-rauc-process-lab>")
set_tests_properties(ota-boot-handler-contract PROPERTIES TIMEOUT 20 LABELS ota_boot_source)
target_include_directories(sbk-edge-ota-staging-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-ota-staging-tests PRIVATE sbk_edge_build_options sbk::edge::update_staging GTest::gtest_main OpenSSL::Crypto)
gtest_discover_tests(sbk-edge-ota-staging-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 20 LABELS ota_staging)
add_executable(sbk-edge-ota-rl06-tests unit/update/rl06_acceptance_test.cpp)
target_include_directories(sbk-edge-ota-rl06-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit"
  "${PROJECT_SOURCE_DIR}/apps/update-agent/include")
target_link_libraries(sbk-edge-ota-rl06-tests PRIVATE sbk_edge_build_options sbk::edge::update_staging GTest::gtest_main OpenSSL::Crypto)
sbk_edge_discover_gtest_labels(TARGET sbk-edge-ota-rl06-tests TIMEOUT 20 LABELS rl06 ota_staging)
add_executable(sbk-edge-ota-release-tests unit/update/release_manifest_test.cpp)
target_link_libraries(sbk-edge-ota-release-tests PRIVATE sbk_edge_build_options sbk::edge::update_release
  nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator OpenSSL::Crypto GTest::gtest_main)
target_compile_definitions(sbk-edge-ota-release-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-ota-release-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS ota_release)

add_executable(sbk-edge-release-signing-policy-tests unit/update/signing_policy_test.cpp)
target_link_libraries(sbk-edge-release-signing-policy-tests PRIVATE sbk_edge_build_options sbk::edge::update_release
  nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
target_compile_definitions(sbk-edge-release-signing-policy-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
sbk_edge_discover_gtest_labels(TARGET sbk-edge-release-signing-policy-tests TIMEOUT 15 LABELS rl08 ota_release)
add_executable(sbk-edge-ota-storage-reader-tests unit/update/storage_readers_test.cpp)
target_link_libraries(sbk-edge-ota-storage-reader-tests PRIVATE sbk_edge_build_options sbk::edge::update_release
  nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator GTest::gtest_main)
target_compile_definitions(sbk-edge-ota-storage-reader-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-ota-storage-reader-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS ota_release)
add_executable(sbk-edge-release-probe lab/release_manifest_probe.cpp)
target_link_libraries(sbk-edge-release-probe PRIVATE sbk_edge_build_options sbk::edge::update_release
  sbk::edge::platform nlohmann_json::nlohmann_json)

add_executable(sbk-edge-ota-trial-tests unit/update/trial_health_test.cpp)
target_link_libraries(sbk-edge-ota-trial-tests PRIVATE sbk_edge_build_options sbk::edge::update GTest::gtest_main)
gtest_discover_tests(sbk-edge-ota-trial-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10 LABELS ota_trial)
add_executable(sbk-edge-ota-journal-tests unit/update/trial_journal_test.cpp)
target_include_directories(sbk-edge-ota-journal-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-ota-journal-tests PRIVATE sbk_edge_build_options sbk::edge::update_state sbk::edge::platform_linux
  nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
gtest_discover_tests(sbk-edge-ota-journal-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS ota_trial)
add_executable(sbk-edge-ota-journal-inspection-tests unit/update/trial_journal_inspection_test.cpp)
target_include_directories(sbk-edge-ota-journal-inspection-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-ota-journal-inspection-tests PRIVATE sbk_edge_build_options sbk::edge::update_state
  sbk::edge::platform_linux nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
gtest_discover_tests(sbk-edge-ota-journal-inspection-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS ota_trial)
add_executable(sbk-edge-ota-confirmation-tests unit/update/confirmation_owner_test.cpp unit/update/lab_clock_test.cpp)
add_executable(sbk-edge-confirmation-channel-tests unit/update/confirmation_channel_test.cpp)
target_link_libraries(sbk-edge-confirmation-channel-tests PRIVATE sbk_edge_build_options
  sbk::edge::confirmation_backend nlohmann_json::nlohmann_json GTest::gtest_main Threads::Threads)
gtest_discover_tests(sbk-edge-confirmation-channel-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  PROPERTIES TIMEOUT 15 LABELS ota_confirmation_channel)
add_test(NAME ota-confirmation-channel-process COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/integration/confirmation_channel_test.py" "$<TARGET_FILE:sbk-edge-update-lab>")
set_tests_properties(ota-confirmation-channel-process PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77 LABELS ota_confirmation_channel)
target_include_directories(sbk-edge-ota-confirmation-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${PROJECT_SOURCE_DIR}/apps/update-agent")
target_link_libraries(sbk-edge-ota-confirmation-tests PRIVATE sbk_edge_build_options sbk::edge::update_state sbk::edge::platform_linux GTest::gtest_main)
gtest_discover_tests(sbk-edge-ota-confirmation-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS ota_trial)
add_executable(sbk-edge-ota-service-health-tests unit/update/service_health_test.cpp)
target_link_libraries(sbk-edge-ota-service-health-tests PRIVATE sbk_edge_build_options sbk::edge::update_service_health
  nlohmann_json::nlohmann_json GTest::gtest_main)
gtest_discover_tests(sbk-edge-ota-service-health-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10 LABELS ota_trial)
add_executable(sbk-edge-ota-health-probe lab/ota_health_probe.cpp)
target_link_libraries(sbk-edge-ota-health-probe PRIVATE sbk_edge_build_options sbk::edge::update_service_health
  sbk::edge::platform nlohmann_json::nlohmann_json)
add_executable(sbk-edge-ota-file-backend-tests unit/update/file_backend_test.cpp)
target_include_directories(sbk-edge-ota-file-backend-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-ota-file-backend-tests PRIVATE sbk_edge_build_options sbk::edge::update_file_backend
  sbk::edge::platform_linux nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
gtest_discover_tests(sbk-edge-ota-file-backend-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS ota_trial)
add_executable(sbk-edge-ota-rl02-tests unit/update/rl02_state_machine_test.cpp)
target_include_directories(sbk-edge-ota-rl02-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-ota-rl02-tests PRIVATE sbk_edge_build_options sbk::edge::update_state sbk::edge::platform_linux
  nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main Threads::Threads)
if(TARGET sbk_edge_update_file_backend)
  target_link_libraries(sbk-edge-ota-rl02-tests PRIVATE sbk::edge::update_file_backend)
  target_compile_definitions(sbk-edge-ota-rl02-tests PRIVATE SBK_EDGE_HAS_FILE_BACKEND=1)
endif()
sbk_edge_discover_gtest_labels(TARGET sbk-edge-ota-rl02-tests TIMEOUT 120 LABELS rl02 ota_trial concurrency)
add_executable(sbk-edge-ota-rl07-tests unit/update/rl07_job_service_test.cpp)
target_include_directories(sbk-edge-ota-rl07-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-ota-rl07-tests PRIVATE sbk_edge_build_options sbk::edge::update_state sbk::edge::platform_linux
  nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main Threads::Threads)
sbk_edge_discover_gtest_labels(TARGET sbk-edge-ota-rl07-tests TIMEOUT 180 LABELS rl07 ota_trial concurrency)
add_executable(sbk-edge-rl07-runtime-ipc-tests unit/update/rl07_runtime_maintenance_ipc_test.cpp)
target_include_directories(sbk-edge-rl07-runtime-ipc-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-rl07-runtime-ipc-tests PRIVATE sbk_edge_build_options sbk_edge_runtime_maintenance_client
  sbk::edge::update_state sbk::edge::platform_linux nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main Threads::Threads)
sbk_edge_discover_gtest_labels(TARGET sbk-edge-rl07-runtime-ipc-tests TIMEOUT 30 LABELS rl07 ota_trial concurrency)
if(TARGET sbk_edge_update_file_backend AND TARGET sbk_edge_ota_update_coordinator)
  add_executable(sbk-edge-ota-coordinator-e2e-tests unit/update/ota_update_coordinator_e2e_test.cpp)
  target_include_directories(sbk-edge-ota-coordinator-e2e-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
  target_link_libraries(sbk-edge-ota-coordinator-e2e-tests PRIVATE sbk_edge_build_options sbk::edge::ota_update_coordinator
    sbk::edge::update_file_backend sbk::edge::platform_linux nlohmann_json::nlohmann_json GTest::gtest_main Threads::Threads)
  sbk_edge_discover_gtest_labels(TARGET sbk-edge-ota-coordinator-e2e-tests TIMEOUT 60 LABELS rl07 rl02 ota_trial)
endif()
add_test(NAME ota-update-process COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/ota_update_test.py"
  "$<TARGET_FILE:sbk-edge-update-lab>")
set_tests_properties(ota-update-process PROPERTIES TIMEOUT 45 LABELS ota_trial)
if(TARGET sbk-edge-ota-coordinator-lab)
  add_test(NAME ota-coordinator-process COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/ota_coordinator_process_test.py" "$<TARGET_FILE:sbk-edge-ota-coordinator-lab>")
  set_tests_properties(ota-coordinator-process PROPERTIES TIMEOUT 60 LABELS "rl07;rl02;ota_trial")
endif()

add_executable(sbk-edge-polling-owner-tests unit/manager/polling_owner_test.cpp)
target_include_directories(sbk-edge-polling-owner-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${PROJECT_SOURCE_DIR}/apps/manager")
target_link_libraries(sbk-edge-polling-owner-tests PRIVATE sbk_edge_build_options sbk::edge::polling_owner
  nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-polling-owner-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
if(TARGET sbk_edge_device_polling)
  target_link_libraries(sbk-edge-polling-owner-tests PRIVATE sbk_edge_device_polling)
  target_compile_definitions(sbk-edge-polling-owner-tests PRIVATE SBK_EDGE_TEST_RUNTIME_POLLING=1)
endif()
gtest_discover_tests(sbk-edge-polling-owner-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS manager_polling)

add_executable(sbk-edge-manager-config-tests unit/ipc/manager_config_test.cpp
  unit/ipc/manager_config_branch_test.cpp
  unit/ipc/manager_config_catalog_test.cpp
    unit/ipc/manager_archive_catalog_test.cpp
  unit/ipc/manager_config_lifetime_test.cpp unit/ipc/manager_config_pressure_test.cpp
  unit/ipc/credential_frame_test.cpp unit/ipc/credential_bundle_test.cpp)
target_include_directories(sbk-edge-manager-config-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit"
  "${PROJECT_SOURCE_DIR}/libs/ipc/transport" "${PROJECT_SOURCE_DIR}/libs/ipc/manager_config")
target_link_libraries(sbk-edge-manager-config-tests PRIVATE sbk_edge_build_options sbk::edge::manager_config_transport
  sbk::edge::ipc_transport sbk::edge::runtime_core sbk::edge::config_ipc_adapter
  sbk_edge_cppzmq sbk_edge_manager_config_wire nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
target_compile_definitions(sbk-edge-manager-config-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
  add_executable(sbk-edge-archive-catalog-ipc-tests unit/manager/archive_catalog_ipc_test.cpp)
  target_include_directories(sbk-edge-archive-catalog-ipc-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
  target_link_libraries(sbk-edge-archive-catalog-ipc-tests PRIVATE sbk_edge_build_options sbk::edge::archive_catalog_ipc GTest::gtest_main)
  if(TARGET sbk_edge_iec104_archive)
    add_executable(sbk-edge-connector-time-tests unit/connector/time_client_test.cpp)
    target_include_directories(sbk-edge-connector-time-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${PROJECT_SOURCE_DIR}/apps/connector")
    target_link_libraries(sbk-edge-connector-time-tests PRIVATE sbk_edge_build_options sbk::edge::manager_config_transport
      sbk::edge::iec104_archive nlohmann_json::nlohmann_json GTest::gtest_main)
    gtest_discover_tests(sbk-edge-connector-time-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 20 LABELS time)
    target_link_libraries(sbk-edge-archive-catalog-ipc-tests PRIVATE sbk::edge::iec104_archive)
    target_compile_definitions(sbk-edge-archive-catalog-ipc-tests PRIVATE SBK_EDGE_TEST_IEC104_ARCHIVE=1)
  endif()
  if(CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64" AND SBK_EDGE_QEMU_ARM64_ROOT)
    foreach(archive_test_target sbk-edge-manager-config-tests sbk-edge-archive-catalog-ipc-tests)
      set_property(TARGET "${archive_test_target}" PROPERTY CROSSCOMPILING_EMULATOR
        "bash;${PROJECT_SOURCE_DIR}/tools/qemu/run-arm64-user-test.sh;${SBK_EDGE_QEMU_ARM64_ROOT}")
    endforeach()
  endif()
  gtest_discover_tests(sbk-edge-manager-config-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30 LABELS manager_config)
  gtest_discover_tests(sbk-edge-archive-catalog-ipc-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS archive_catalog)
add_executable(sbk-edge-manager-config-lab "${PROJECT_SOURCE_DIR}/apps/manager/config_ipc_lab.cpp")
target_include_directories(sbk-edge-manager-config-lab PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${CMAKE_CURRENT_SOURCE_DIR}/lab")
target_link_libraries(sbk-edge-manager-config-lab PRIVATE sbk_edge_build_options sbk::edge::config_ipc_adapter
  sbk::edge::ipc_transport sbk::edge::polling_owner sbk::edge::config_catalog_ipc sbk::edge::archive_catalog_ipc
  sbk::edge::time_owner sbk::edge::config_branch_bootstrap sbk::edge::config_branch_broker sbk::edge::config_branch_ipc
  sbk::edge::update_source_catalog nlohmann_json::nlohmann_json)
if(SBK_EDGE_ENABLE_HORUS_OTA_BENCH AND SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION)
  target_sources(sbk-edge-manager-config-lab PRIVATE "${PROJECT_SOURCE_DIR}/apps/manager/production_config_main.cpp")
  target_link_libraries(sbk-edge-manager-config-lab PRIVATE sbk::edge::root_job_broker
    sbk::edge::installed_bootstrap sbk::edge::platform_linux)
  target_compile_definitions(sbk-edge-manager-config-lab PRIVATE SBK_EDGE_HORUS_WAN_BENCH=1)
endif()
if(SBK_EDGE_ENABLE_HISTORY_STORAGE)
  target_link_libraries(sbk-edge-manager-config-lab PRIVATE sbk_edge_history_ingest)
  target_compile_definitions(sbk-edge-manager-config-lab PRIVATE SBK_EDGE_ENABLE_HISTORY_STORAGE=1)
endif()
if(SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY)
  target_link_libraries(sbk-edge-manager-config-lab PRIVATE sbk_edge_journal_completion_observer)
  target_compile_definitions(sbk-edge-manager-config-lab PRIVATE SBK_EDGE_ENABLE_MANAGER_OBSERVABILITY)
  add_test(NAME op02-manager-process COMMAND "${Python3_EXECUTABLE}" -B
    "${PROJECT_SOURCE_DIR}/apps/manager/observability/tests/manager_process_test.py"
    "$<TARGET_FILE:sbk-edge-manager-config-lab>" "${PROJECT_SOURCE_DIR}/tests/fixtures/config/site")
  set_tests_properties(op02-manager-process PROPERTIES TIMEOUT 45 LABELS manager_config)
  add_test(NAME op02-manager-reset-process COMMAND "${Python3_EXECUTABLE}" -B
    "${PROJECT_SOURCE_DIR}/apps/manager/observability/tests/manager_reset_process_test.py"
    "$<TARGET_FILE:sbk-edge-manager-config-lab>" "${PROJECT_SOURCE_DIR}/tests/fixtures/config/site")
  set_tests_properties(op02-manager-reset-process PROPERTIES TIMEOUT 100 LABELS manager_config)
endif()
target_compile_definitions(sbk-edge-manager-config-lab PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
if(TARGET sbk_edge_mx05_alarm_service)
  target_link_libraries(sbk-edge-manager-config-lab PRIVATE sbk_edge_mx05_alarm_service)
  target_compile_definitions(sbk-edge-manager-config-lab PRIVATE SBK_EDGE_ENABLE_MX05_LAB)
  add_executable(mx05_alarm_service_test "${PROJECT_SOURCE_DIR}/apps/manager/observability/tests/mx05_alarm_service_test.cpp")
  target_link_libraries(mx05_alarm_service_test PRIVATE sbk_edge_build_options sbk_edge_mx05_alarm_service)
  add_test(NAME mx05-worker-unit COMMAND mx05_alarm_service_test)
  set_tests_properties(mx05-worker-unit PROPERTIES TIMEOUT 15 LABELS mx05)
  if(NOT CMAKE_CROSSCOMPILING AND TARGET sbk-edge-runtime-service AND TARGET sbk-edge-ipc-lab AND TARGET sbk-edge-dv01-rtu-lab)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME mx05-runtime-manager-process COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/mx05_runtime_manager_test.py"
      "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>"
      "$<TARGET_FILE:sbk-edge-ipc-lab>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>"
      "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json")
    set_tests_properties(mx05-runtime-manager-process PROPERTIES TIMEOUT 120 LABELS mx05
      ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
  endif()
endif()
target_compile_definitions(sbk-edge-release-files-tests PRIVATE SBK_EDGE_CONFIG_BRANCH_MANAGER="$<TARGET_FILE:sbk-edge-manager-config-lab>")
add_dependencies(sbk-edge-release-files-tests sbk-edge-manager-config-lab)
install(TARGETS sbk-edge-manager-config-lab RUNTIME DESTINATION bin COMPONENT GatewayDevelopment)
add_test(NAME manager-config-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/manager_config_test.py"
  "$<TARGET_FILE:sbk-edge-manager-config-lab>")
set_tests_properties(manager-config-process PROPERTIES TIMEOUT 45 LABELS manager_config)
add_test(NAME manager-config-schema-contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unit/ipc/schema_contract_test.py"
  "${PROJECT_BINARY_DIR}/libs/ipc/generated/manager-config-v1.descriptor.pb"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/ipc/manager_config/v1/descriptor.sha256")
set_tests_properties(manager-config-schema-contract PROPERTIES TIMEOUT 10 LABELS manager_config)

add_executable(sbk-edge-manager-unix-spike EXCLUDE_FROM_ALL lab/manager_unix_ipc_lab.cpp)
target_include_directories(sbk-edge-manager-unix-spike PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-manager-unix-spike PRIVATE sbk_edge_build_options sbk::edge::config_ipc_adapter
  sbk_edge_ipc_clock sbk::edge::platform_linux nlohmann_json::nlohmann_json OpenSSL::Crypto)
target_compile_definitions(sbk-edge-manager-unix-spike PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")

add_executable(sbk-edge-net-agent-tests unit/net_agent/network_agent_test.cpp unit/net_agent/netlink_message_test.cpp
  unit/net_agent/dhcp_lab_client_test.cpp unit/net_agent/firewall_policy_test.cpp unit/net_agent/production_ethernet_test.cpp)
target_include_directories(sbk-edge-net-agent-tests PRIVATE "${PROJECT_SOURCE_DIR}/platform/linux/src"
  "${PROJECT_SOURCE_DIR}/apps/net-agent")
target_link_libraries(sbk-edge-net-agent-tests PRIVATE sbk_edge_build_options sbk::edge::net_agent
  sbk::edge::config sbk::edge::platform_linux sbk_edge_net_agent_linux_lab nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-net-agent-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-net-agent-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS net_agent)

add_executable(sbk-edge-net-agent-lab unit/net_agent/net_agent_lab.cpp)
target_link_libraries(sbk-edge-net-agent-lab PRIVATE sbk_edge_build_options sbk::edge::net_agent
  sbk_edge_net_agent_linux_lab sbk::edge::manager_config_transport sbk::edge::config nlohmann_json::nlohmann_json)
add_executable(sbk-edge-qemu-wan-lan-load EXCLUDE_FROM_ALL qemu/wan-lan-256mib-load.cpp)
target_link_libraries(sbk-edge-qemu-wan-lan-load PRIVATE sbk_edge_build_options
  sbk::edge::ipc_transport sbk::edge::manager_config_transport)
if(SBK_EDGE_ENABLE_IPSEC_LAB)
  add_executable(sbk-edge-ipsec-vp02-lab lab/ipsec_vp02_lab.cpp)
  target_include_directories(sbk-edge-ipsec-vp02-lab PRIVATE "${PROJECT_SOURCE_DIR}/apps/net-agent")
  target_link_libraries(sbk-edge-ipsec-vp02-lab PRIVATE sbk_edge_build_options sbk_edge_net_agent_linux_lab
    sbk::edge::config sbk::edge::manager_config_transport)
  add_executable(sbk-edge-vp03-vici-credential-probe EXCLUDE_FROM_ALL lab/vp03_vici_credential_probe.cpp)
  target_link_libraries(sbk-edge-vp03-vici-credential-probe PRIVATE sbk_edge_build_options
    sbk_edge_vici_lab sbk::edge::vpn)
  add_executable(sbk-edge-vici-credential-tests unit/platform/vici_credential_test.cpp)
  target_link_libraries(sbk-edge-vici-credential-tests PRIVATE sbk_edge_build_options
    sbk_edge_vici_lab GTest::gtest_main)
  gtest_discover_tests(sbk-edge-vici-credential-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
    PROPERTIES TIMEOUT 15 LABELS vici_credentials)
endif()
add_test(NAME net-agent-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/net_agent_test.py"
  "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-net-agent-lab>"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/config/site/lab-2eth.hardware.json")
set_tests_properties(net-agent-process PROPERTIES TIMEOUT 50 LABELS net_agent)
add_test(NAME net-agent-netns COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/net_agent_netns_test.py"
  "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-net-agent-lab>"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/config/site/lab-2eth.hardware.json"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/config/net-agent")
set_tests_properties(net-agent-netns PROPERTIES TIMEOUT 100 LABELS "net_agent;netns" SKIP_RETURN_CODE 77)
add_test(NAME net-agent-dhcp-netns COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/integration/net_agent_dhcp_netns_test.py"
  "${PROJECT_SOURCE_DIR}/build/nt02-n3-tools"
  "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-net-agent-lab>"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/config/site/lab-2eth.hardware.json")
set_tests_properties(net-agent-dhcp-netns PROPERTIES TIMEOUT 110 LABELS "net_agent;netns" SKIP_RETURN_CODE 77)
add_test(NAME net-agent-firewall-netns COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/integration/net_agent_firewall_netns_test.py"
  "${PROJECT_SOURCE_DIR}/build/nt02-n3-tools" "${PROJECT_SOURCE_DIR}/build/evidence/nt03-f0/tools/root"
  "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-net-agent-lab>"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/config/site/lab-2eth.hardware.json")
set_tests_properties(net-agent-firewall-netns PROPERTIES TIMEOUT 100 LABELS "net_agent;netns;firewall" SKIP_RETURN_CODE 77)

add_executable(sbk-edge-config-owner-tests unit/manager/config_owner_test.cpp unit/manager/config_apply_test.cpp unit/manager/factory_reset_test.cpp
  unit/manager/config_branch_prepare_test.cpp unit/manager/config_branch_files_test.cpp)
target_include_directories(sbk-edge-config-owner-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${PROJECT_SOURCE_DIR}/apps/manager")
target_link_libraries(sbk-edge-config-owner-tests PRIVATE sbk_edge_build_options sbk::edge::config_owner
  sbk::edge::config_branch_ipc sbk::edge::config_branch_activation sbk::edge::config_branch_broker sbk::edge::config_ipc_adapter
  sbk::edge::platform_linux nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-config-owner-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-config-owner-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  TEST_LIST sbk_edge_owner_cases PROPERTIES TIMEOUT 20 LABELS config_owner)
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/config_owner_labels.cmake")
add_executable(sbk-edge-config-owner-probe unit/manager/config_owner_process.cpp)
target_include_directories(sbk-edge-config-owner-probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-config-owner-probe PRIVATE sbk_edge_build_options sbk::edge::config_owner
  sbk::edge::platform_linux nlohmann_json::nlohmann_json)
target_compile_definitions(sbk-edge-config-owner-probe PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
add_test(NAME config-owner-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/config_owner_test.py"
  "$<TARGET_FILE:sbk-edge-config-owner-probe>")
set_tests_properties(config-owner-process PROPERTIES TIMEOUT 60 LABELS config_owner)
add_executable(sbk-edge-config-backup-probe unit/manager/config_backup_process.cpp)
target_include_directories(sbk-edge-config-backup-probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${PROJECT_SOURCE_DIR}/apps/manager")
target_link_libraries(sbk-edge-config-backup-probe PRIVATE sbk_edge_build_options sbk::edge::config_owner
  sbk_edge_config_backup_server sbk::edge::platform_linux nlohmann_json::nlohmann_json)
target_compile_definitions(sbk-edge-config-backup-probe PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
add_test(NAME op03-config-backup-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/config_backup_test.py"
  "$<TARGET_FILE:sbk-edge-config-backup-probe>")
set_tests_properties(op03-config-backup-process PROPERTIES TIMEOUT 90 LABELS "op03;config_owner")
add_executable(sbk-edge-factory-reset-probe unit/manager/factory_reset_process.cpp)
target_include_directories(sbk-edge-factory-reset-probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-factory-reset-probe PRIVATE sbk_edge_build_options sbk::edge::config_owner
  sbk::edge::platform_linux nlohmann_json::nlohmann_json OpenSSL::Crypto)
target_compile_definitions(sbk-edge-factory-reset-probe PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
add_test(NAME factory-reset-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/factory_reset_test.py"
  "$<TARGET_FILE:sbk-edge-factory-reset-probe>")
set_tests_properties(factory-reset-process PROPERTIES TIMEOUT 90 LABELS config_owner)

add_executable(sbk-edge-site-config-tests unit/config/site_config_test.cpp)
target_link_libraries(sbk-edge-site-config-tests PRIVATE sbk_edge_build_options
  sbk::edge::config nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-site-config-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-site-config-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  PROPERTIES TIMEOUT 15 LABELS site_config)

add_executable(sbk-edge-vpn-credential-tests unit/vpn/credential_validation_test.cpp)
target_link_libraries(sbk-edge-vpn-credential-tests PRIVATE sbk_edge_build_options
  sbk::edge::vpn OpenSSL::Crypto GTest::gtest_main)
gtest_discover_tests(sbk-edge-vpn-credential-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  PROPERTIES TIMEOUT 15 LABELS vpn_credentials)

add_executable(sbk-edge-vpn-credential-store-tests unit/vpn/credential_store_test.cpp)
target_include_directories(sbk-edge-vpn-credential-store-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit"
  "${PROJECT_SOURCE_DIR}/libs/vpn/src")
target_link_libraries(sbk-edge-vpn-credential-store-tests PRIVATE sbk_edge_build_options sbk::edge::vpn
  sbk::edge::platform_linux OpenSSL::Crypto GTest::gtest_main)
gtest_discover_tests(sbk-edge-vpn-credential-store-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  PROPERTIES TIMEOUT 15 LABELS vpn_credential_store)

add_executable(sbk-edge-vpn-credential-v2-tests unit/vpn/credential_store_v2_test.cpp)
target_include_directories(sbk-edge-vpn-credential-v2-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-vpn-credential-v2-tests PRIVATE sbk_edge_build_options sbk::edge::vpn
  sbk::edge::platform_linux OpenSSL::Crypto GTest::gtest_main)
sbk_edge_discover_gtest_labels(TARGET sbk-edge-vpn-credential-v2-tests TIMEOUT 15 LABELS vp03 vp03_v2 vpn_credential_store)

add_executable(sbk-edge-credential-owner-tests unit/manager/credential_owner_test.cpp)
target_include_directories(sbk-edge-credential-owner-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-credential-owner-tests PRIVATE sbk_edge_build_options sbk::edge::credential_owner
  sbk::edge::ipc_transport sbk::edge::platform_linux OpenSSL::Crypto GTest::gtest_main)
sbk_edge_discover_gtest_labels(TARGET sbk-edge-credential-owner-tests TIMEOUT 30 LABELS vp03 vp03_owner concurrency)

add_executable(sbk-edge-ipsec-credential-lifecycle-tests unit/net_agent/ipsec_credential_lifecycle_test.cpp)
target_include_directories(sbk-edge-ipsec-credential-lifecycle-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-ipsec-credential-lifecycle-tests PRIVATE sbk_edge_build_options
  sbk::edge::credential_owner sbk::edge::net_agent sbk::edge::platform_linux OpenSSL::Crypto GTest::gtest_main)
sbk_edge_discover_gtest_labels(TARGET sbk-edge-ipsec-credential-lifecycle-tests TIMEOUT 20 LABELS vp03 vp03_lifecycle net_agent)

add_executable(sbk-edge-uplink-failover-tests unit/net_agent/uplink_failover_test.cpp)
target_link_libraries(sbk-edge-uplink-failover-tests PRIVATE sbk_edge_build_options
  sbk::edge::net_agent nlohmann_json::nlohmann_json GTest::gtest_main)
sbk_edge_discover_gtest_labels(TARGET sbk-edge-uplink-failover-tests TIMEOUT 20 LABELS nt05 net_agent concurrency)

add_executable(sbk-edge-mx10-support-session-tests unit/manager/mx10_support_session_test.cpp)
target_link_libraries(sbk-edge-mx10-support-session-tests PRIVATE sbk_edge_build_options
  sbk::edge::web_auth nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
sbk_edge_discover_gtest_labels(TARGET sbk-edge-mx10-support-session-tests TIMEOUT 30 LABELS mx10 concurrency)

add_executable(sbk-edge-commissioning-tests unit/commissioning/commissioning_test.cpp)
target_link_libraries(sbk-edge-commissioning-tests PRIVATE sbk_edge_build_options
  sbk::edge::commissioning sbk::edge::domain nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
sbk_edge_discover_gtest_labels(TARGET sbk-edge-commissioning-tests TIMEOUT 60 LABELS op06 mx01 concurrency)

add_executable(sbk-edge-commissioning-pty-tests unit/commissioning/bus_owner_pty_scan_test.cpp)
target_link_libraries(sbk-edge-commissioning-pty-tests PRIVATE sbk_edge_build_options sbk::edge::commissioning
  GTest::gtest_main Threads::Threads util)
sbk_edge_discover_gtest_labels(TARGET sbk-edge-commissioning-pty-tests TIMEOUT 30 LABELS op06 mx01 concurrency)

add_executable(sbk-edge-op04-auth-tests unit/manager/op04_auth_matrix_test.cpp)
target_link_libraries(sbk-edge-op04-auth-tests PRIVATE sbk_edge_build_options
  sbk::edge::web_auth nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator OpenSSL::Crypto GTest::gtest_main)
target_compile_definitions(sbk-edge-op04-auth-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
sbk_edge_discover_gtest_labels(TARGET sbk-edge-op04-auth-tests TIMEOUT 300 LABELS op04 web_auth concurrency)

add_executable(sbk-edge-vpn-credential-lab EXCLUDE_FROM_ALL lab/vpn_credential_lab.cpp)
target_include_directories(sbk-edge-vpn-credential-lab PRIVATE "${PROJECT_SOURCE_DIR}/libs/vpn/src")
target_link_libraries(sbk-edge-vpn-credential-lab PRIVATE sbk_edge_build_options sbk::edge::vpn
  sbk::edge::platform_linux nlohmann_json::nlohmann_json)
add_test(NAME vpn-credential-store-process COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/integration/vpn_credential_store_test.py" "$<TARGET_FILE:sbk-edge-vpn-credential-lab>")
set_tests_properties(vpn-credential-store-process PROPERTIES TIMEOUT 45 LABELS vpn_credential_store SKIP_RETURN_CODE 77)

add_executable(sbk-edge-file-store-tests unit/storage/file_config_store_test.cpp unit/storage/config_reset_test.cpp
  unit/storage/storage_inventory_test.cpp unit/storage/config_branch_import_test.cpp)
target_include_directories(sbk-edge-file-store-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${PROJECT_SOURCE_DIR}/libs/storage/src")
target_link_libraries(sbk-edge-file-store-tests PRIVATE sbk_edge_build_options sbk::edge::storage
  sbk::edge::platform_linux nlohmann_json::nlohmann_json GTest::gtest_main OpenSSL::Crypto)
target_compile_definitions(sbk-edge-file-store-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-file-store-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  PROPERTIES TIMEOUT 30 LABELS file_storage)
add_executable(sbk-edge-durable-files-tests unit/platform/durable_files_test.cpp)
target_include_directories(sbk-edge-durable-files-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-durable-files-tests PRIVATE sbk_edge_build_options sbk::edge::platform_linux GTest::gtest_main)
gtest_discover_tests(sbk-edge-durable-files-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  PROPERTIES TIMEOUT 15 LABELS file_storage)
add_executable(sbk-edge-file-store-probe unit/storage/file_store_process.cpp)
target_include_directories(sbk-edge-file-store-probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-file-store-probe PRIVATE sbk_edge_build_options sbk::edge::storage
  sbk::edge::platform_linux nlohmann_json::nlohmann_json)
add_test(NAME file-config-store-process COMMAND "${Python3_EXECUTABLE}"
  "${CMAKE_CURRENT_SOURCE_DIR}/integration/file_config_store_test.py" "$<TARGET_FILE:sbk-edge-file-store-probe>")
set_tests_properties(file-config-store-process PROPERTIES TIMEOUT 90 LABELS file_storage)
find_package(Threads REQUIRED)
add_executable(sbk-edge-device-snapshot-tests unit/domain/device_snapshot_test.cpp unit/domain/storage_feedback_test.cpp)
target_link_libraries(sbk-edge-device-snapshot-tests PRIVATE sbk_edge_build_options sbk::edge::domain GTest::gtest_main Threads::Threads)
gtest_discover_tests(sbk-edge-device-snapshot-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)

add_executable(sbk-edge-site-power-tests unit/control/site_power_test.cpp)
target_link_libraries(sbk-edge-site-power-tests PRIVATE sbk_edge_build_options sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-site-power-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
add_executable(sbk-edge-command-arbitration-tests unit/control/command_arbitration_test.cpp)
target_link_libraries(sbk-edge-command-arbitration-tests PRIVATE sbk_edge_build_options sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-command-arbitration-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
add_executable(sbk-edge-export-limits-tests unit/control/export_limits_test.cpp)
target_link_libraries(sbk-edge-export-limits-tests PRIVATE sbk_edge_build_options sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-export-limits-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
add_executable(sbk-edge-tou-tests unit/control/tou_schedule_test.cpp)
target_link_libraries(sbk-edge-tou-tests PRIVATE sbk_edge_build_options sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-tou-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
add_executable(sbk-edge-bess-dispatch-tests unit/control/bess_dispatch_test.cpp)
target_link_libraries(sbk-edge-bess-dispatch-tests PRIVATE sbk_edge_build_options sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-bess-dispatch-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
add_executable(sbk-edge-reactive-pq-tests unit/control/reactive_pq_test.cpp)
target_link_libraries(sbk-edge-reactive-pq-tests PRIVATE sbk_edge_build_options sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-reactive-pq-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10 LABELS mx04)
add_executable(sbk-edge-pv-deviation-tests unit/analytics/pv_deviation_test.cpp)
target_link_libraries(sbk-edge-pv-deviation-tests PRIVATE sbk_edge_build_options sbk::edge::analytics GTest::gtest_main)
gtest_discover_tests(sbk-edge-pv-deviation-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10 LABELS mx06)
add_executable(sbk-edge-demand-ledger-tests unit/analytics/demand_ledger_test.cpp)
target_link_libraries(sbk-edge-demand-ledger-tests PRIVATE sbk_edge_build_options sbk::edge::analytics GTest::gtest_main)
gtest_discover_tests(sbk-edge-demand-ledger-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10 LABELS mx09)
add_executable(sbk-edge-fleet-config-tests unit/config/fleet_config_test.cpp)
target_link_libraries(sbk-edge-fleet-config-tests PRIVATE sbk_edge_build_options sbk::edge::fleet_config GTest::gtest_main)
gtest_discover_tests(sbk-edge-fleet-config-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10 LABELS mx07)
add_executable(sbk-edge-io-inventory-tests unit/domain/io_inventory_test.cpp unit/config/io_hardware_loader_test.cpp)
target_link_libraries(sbk-edge-io-inventory-tests PRIVATE sbk_edge_build_options sbk::edge::io_config nlohmann_json::nlohmann_json GTest::gtest_main)
gtest_discover_tests(sbk-edge-io-inventory-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10 LABELS mx03)
add_executable(sbk-edge-evn-projection-tests unit/protocols/evn_projection_test.cpp)
target_link_libraries(sbk-edge-evn-projection-tests PRIVATE sbk_edge_build_options sbk::edge::modbus_evn GTest::gtest_main)
gtest_discover_tests(sbk-edge-evn-projection-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
add_executable(sbk-edge-evn-control-tests unit/protocols/evn_control_test.cpp)
target_link_libraries(sbk-edge-evn-control-tests PRIVATE sbk_edge_build_options sbk::edge::modbus_evn sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-evn-control-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
if(SBK_EDGE_ENABLE_IEC104_LAB)
  add_executable(sbk-edge-iec104-monitoring-tests unit/protocols/iec104_monitoring_test.cpp unit/protocols/iec104_control_test.cpp)
  target_link_libraries(sbk-edge-iec104-monitoring-tests PRIVATE sbk_edge_build_options sbk::edge::iec104 GTest::gtest_main)
  gtest_discover_tests(sbk-edge-iec104-monitoring-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
  add_executable(sbk-edge-iec104-listener-tests unit/protocols/iec104_listener_test.cpp)
  target_compile_definitions(sbk-edge-iec104-listener-tests PRIVATE SBK_EDGE_IEC104_LAB=1)
  target_include_directories(sbk-edge-iec104-listener-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/qemu")
  target_link_libraries(sbk-edge-iec104-listener-tests PRIVATE sbk_edge_build_options sbk::edge::iec104 sbk::edge::modbus_evn GTest::gtest_main Threads::Threads)
  gtest_discover_tests(sbk-edge-iec104-listener-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
  if(SBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB)
    add_executable(sbk-edge-iec104-archive-tests unit/protocols/iec104_archive_dependency_test.cpp unit/protocols/iec104_archive_store_test.cpp unit/protocols/iec104_archive_lineage_test.cpp)
    target_link_libraries(sbk-edge-iec104-archive-tests PRIVATE sbk_edge_build_options sbk::edge::iec104_archive sbk::edge::sqlite_archive GTest::gtest_main)
    gtest_discover_tests(sbk-edge-iec104-archive-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
    add_executable(sbk-edge-iec104-archive-catalog-tests unit/protocols/iec104_archive_catalog_test.cpp)
    target_link_libraries(sbk-edge-iec104-archive-catalog-tests PRIVATE sbk_edge_build_options sbk::edge::iec104_archive GTest::gtest_main Threads::Threads)
    gtest_discover_tests(sbk-edge-iec104-archive-catalog-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
    if(NOT CMAKE_CROSSCOMPILING)
      find_package(Python3 REQUIRED COMPONENTS Interpreter)
      add_test(NAME iec104-connector-process COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/integration/iec104_connector_test.py" "$<TARGET_FILE:sbk-edge-connector>")
      add_test(NAME iec104-connector-ipc-process COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/integration/iec104_connector_test.py" "$<TARGET_FILE:sbk-edge-connector>"
        "$<TARGET_FILE:sbk-edge-ipc-lab>" "${PROJECT_SOURCE_DIR}/configs/lab/lab-1rs485-1eth.hardware.json")
      set_tests_properties(iec104-connector-process PROPERTIES TIMEOUT 15)
      set_tests_properties(iec104-connector-ipc-process PROPERTIES TIMEOUT 20)
      if(TARGET sbk_edge_modbus_rtu_lab AND TARGET sbk_edge_modbus_tcp_lab)
        add_test(NAME manager-runtime-polling-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/manager_polling_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json")
        if(SBK_EDGE_ENABLE_HISTORY_STORAGE)
          add_test(NAME history-missing-sd-process COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/history_missing_sd_process_test.py"
            "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
            "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
            "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json")
          set_tests_properties(history-missing-sd-process PROPERTIES TIMEOUT 30 LABELS "manager_config;history"
            ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        endif()
        set_tests_properties(manager-runtime-polling-process PROPERTIES TIMEOUT 60 LABELS manager_polling
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME gateway-managed-boot-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/gateway_boot_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json")
        set_tests_properties(gateway-managed-boot-process PROPERTIES TIMEOUT 90 LABELS manager_polling
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME gateway-startup-reset-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/gateway_boot_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json" --reset)
        set_tests_properties(gateway-startup-reset-process PROPERTIES TIMEOUT 100 LABELS manager_polling
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME gateway-service-permissions-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/gateway_boot_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json" --reset --provision)
        set_tests_properties(gateway-service-permissions-process PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77 LABELS service_permissions
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME gateway-service-health-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/gateway_boot_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json" --reset --provision --health)
        set_tests_properties(gateway-service-health-process PROPERTIES TIMEOUT 150 SKIP_RETURN_CODE 77 LABELS service_permissions
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME gateway-persistent-services-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/gateway_persistence_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json")
        set_tests_properties(gateway-persistent-services-process PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77
          LABELS "service_permissions;ota_preservation"
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME gateway-persistent-services-crash-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/gateway_persistence_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json" --crash)
        set_tests_properties(gateway-persistent-services-crash-process PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77
          LABELS "service_permissions;ota_preservation;fault_injection"
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME gateway-time-service-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/gateway_boot_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json" --reset --provision --health --time)
        set_tests_properties(gateway-time-service-process PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77 LABELS time
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME gateway-ota-health-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/gateway_boot_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json" --reset --provision --health --time
          --ota-health "$<TARGET_FILE:sbk-edge-ota-health-probe>")
        set_tests_properties(gateway-ota-health-process PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77 LABELS ota_trial
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME gateway-update-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/gateway_boot_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json" --reset --provision --health --time
          --update "$<TARGET_FILE:sbk-edge-update-lab>")
        set_tests_properties(gateway-update-process PROPERTIES TIMEOUT 200 SKIP_RETURN_CODE 77 LABELS ota_trial
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME gateway-image-startup-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/gateway_image_boot.py"
          --manager "$<TARGET_FILE:sbk-edge-manager-config-lab>" --runtime "$<TARGET_FILE:sbk-edge-runtime-service>"
          --key-tool "$<TARGET_FILE:sbk-edge-ipc-lab>" --connector "$<TARGET_FILE:sbk-edge-connector>"
          --rtu "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" --tcp "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          --hardware "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json"
          --supervisor "${PROJECT_SOURCE_DIR}/packaging/service/sbk-edge-supervisor.py"
          --updater "$<TARGET_FILE:sbk-edge-update-lab>")
        set_tests_properties(gateway-image-startup-process PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 77 LABELS ota_trial
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME runtime-device-polling-process COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/runtime_polling_test.py"
          "$<TARGET_FILE:sbk-edge-ipc-lab>" "$<TARGET_FILE:sbk-edge-connector>"
          "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json")
        set_tests_properties(runtime-device-polling-process PROPERTIES TIMEOUT 45 LABELS runtime_polling
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME mx06-pv-live-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/mx06_pv_live_test.py"
          "$<TARGET_FILE:sbk-edge-ipc-lab>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-1rs485-1eth.hardware.json")
        set_tests_properties(mx06-pv-live-process PROPERTIES TIMEOUT 45 LABELS "mx06;runtime_polling"
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
      endif()
    endif()
  endif()
endif()
add_executable(sbk-edge-solarbk-registers-tests unit/protocols/solarbk_registers_test.cpp unit/protocols/solarbk_input_map_test.cpp
  unit/protocols/solarbk_control_test.cpp)
target_link_libraries(sbk-edge-solarbk-registers-tests PRIVATE sbk_edge_build_options sbk::edge::modbus_solarbk GTest::gtest_main)
gtest_discover_tests(sbk-edge-solarbk-registers-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
if(SBK_EDGE_ENABLE_RTU_LAB AND SBK_EDGE_ENABLE_TCP_LAB)
  add_executable(sbk-edge-ct01-site-power-lab EXCLUDE_FROM_ALL qemu/ct01-site-power-lab.cpp)
  target_link_libraries(sbk-edge-ct01-site-power-lab PRIVATE sbk_edge_build_options sbk::edge::control sbk::edge::modbus_evn sbk::edge::modbus_solarbk
    nlohmann_json::nlohmann_json Threads::Threads)
  if(SBK_EDGE_ENABLE_IEC104_LAB)
    target_link_libraries(sbk-edge-ct01-site-power-lab PRIVATE sbk::edge::iec104)
    target_compile_definitions(sbk-edge-ct01-site-power-lab PRIVATE SBK_EDGE_IEC104_LAB=1)
  endif()
  if(SBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB)
    target_link_libraries(sbk-edge-ct01-site-power-lab PRIVATE sbk::edge::iec104_archive)
    target_compile_definitions(sbk-edge-ct01-site-power-lab PRIVATE SBK_EDGE_IEC104_ARCHIVE_LAB=1)
  endif()
endif()

add_executable(sbk-edge-device-profile-tests unit/profiles/modbus_read_profile_test.cpp)
target_include_directories(sbk-edge-device-profile-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
target_compile_definitions(sbk-edge-device-profile-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
target_link_libraries(sbk-edge-device-profile-tests PRIVATE sbk_edge_build_options sbk::edge::profiles GTest::gtest_main)
gtest_discover_tests(sbk-edge-device-profile-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)

add_executable(sbk-edge-modbus-profile-package-tests unit/profiles/modbus_profile_package_test.cpp)
target_include_directories(sbk-edge-modbus-profile-package-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fixtures" "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_compile_definitions(sbk-edge-modbus-profile-package-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
target_link_libraries(sbk-edge-modbus-profile-package-tests PRIVATE sbk_edge_build_options sbk::edge::profiles
  sbk::edge::platform_linux nlohmann_json::nlohmann_json GTest::gtest_main)
gtest_discover_tests(sbk-edge-modbus-profile-package-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)

if(TARGET sbk_edge_modbus_rtu_lab)
  add_executable(sbk-edge-mx02-profile-package-lab qemu/mx02-profile-package-lab.cpp)
  target_include_directories(sbk-edge-mx02-profile-package-lab PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
  target_link_libraries(sbk-edge-mx02-profile-package-lab PRIVATE sbk_edge_build_options sbk::edge::profiles
    sbk::edge::config sbk::edge::platform_linux sbk::edge::modbus_rtu_lab nlohmann_json::nlohmann_json)
  set_target_properties(sbk-edge-mx02-profile-package-lab PROPERTIES SKIP_BUILD_RPATH TRUE)
endif()

add_executable(sbk-edge-config-tests unit/config/hardware_loader_test.cpp)
target_link_libraries(sbk-edge-config-tests PRIVATE
  sbk_edge_build_options sbk::edge::config GTest::gtest_main nlohmann_json::nlohmann_json)
target_compile_definitions(sbk-edge-config-tests PRIVATE
  SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-config-tests NO_PRETTY_VALUES
  DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15)

add_test(NAME cli-contract
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/config_cli_test.py"
          "$<TARGET_FILE:sbk-edge-runtime>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(cli-contract PROPERTIES TIMEOUT 30)

add_executable(sbk-edge-mock-resource-tests unit/platform/mock_resource_test.cpp)
target_link_libraries(sbk-edge-mock-resource-tests PRIVATE
  sbk_edge_build_options sbk::edge::platform_mock sbk::edge::config GTest::gtest_main Threads::Threads)
target_compile_definitions(sbk-edge-mock-resource-tests PRIVATE
  SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-mock-resource-tests NO_PRETTY_VALUES
  DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15)

set(profile_fixture "${PROJECT_SOURCE_DIR}/configs/lab/lab-1rs485-1eth.hardware.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${profile_fixture}")
file(SHA256 "${profile_fixture}" SBK_EDGE_PROFILE_FIXTURE_SHA256)
add_executable(sbk-edge-registry-tests
  unit/config/hardware_profile_test.cpp
  unit/domain/hardware_registry_test.cpp
  unit/platform/hardware_registry_store_test.cpp)
target_link_libraries(sbk-edge-registry-tests PRIVATE sbk_edge_build_options
  sbk::edge::platform_linux sbk::edge::platform_mock sbk::edge::config GTest::gtest_main Threads::Threads)
target_compile_definitions(sbk-edge-registry-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}"
  SBK_EDGE_PROFILE_FIXTURE_SHA256="${SBK_EDGE_PROFILE_FIXTURE_SHA256}")
gtest_discover_tests(sbk-edge-registry-tests NO_PRETTY_VALUES
  DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30 LABELS concurrency)

add_executable(sbk-edge-runtime-tests unit/runtime/lab_runtime_test.cpp)
target_link_libraries(sbk-edge-runtime-tests PRIVATE sbk_edge_build_options sbk::edge::lab_runtime
  GTest::gtest_main nlohmann_json::nlohmann_json Threads::Threads)
target_compile_definitions(sbk-edge-runtime-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-runtime-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30 LABELS concurrency)

# Deliberately link no lab/mock or Linux backend. The core must work through
# public contracts with dependencies supplied by the composition root.
add_executable(sbk-edge-runtime-core-tests unit/runtime/runtime_core_test.cpp)
target_link_libraries(sbk-edge-runtime-core-tests PRIVATE sbk_edge_build_options sbk::edge::runtime_core GTest::gtest_main)
target_compile_definitions(sbk-edge-runtime-core-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-runtime-core-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30 LABELS concurrency)

add_test(NAME build-variant-contract
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unit/runtime/build_variant_test.py"
    "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${CMAKE_COMMAND}" "${CMAKE_CXX_COMPILER}")
set_tests_properties(build-variant-contract PROPERTIES TIMEOUT 90)

# Compile the actual main without the lab define or any lab link dependency.
# This test artifact is never installed and is not a production executable.
add_executable(sbk-edge-validation-only-test-cli "${PROJECT_SOURCE_DIR}/apps/runtime/main.cpp")
target_link_libraries(sbk-edge-validation-only-test-cli PRIVATE sbk_edge_build_options
  sbk::edge::config sbk::edge::platform_linux nlohmann_json::nlohmann_json spdlog::spdlog)
target_compile_definitions(sbk-edge-validation-only-test-cli PRIVATE SBK_EDGE_VERSION="${PROJECT_VERSION}")
add_test(NAME runtime-lab-process
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/runtime_lab_test.py"
    "$<TARGET_FILE:sbk-edge-runtime>" "${PROJECT_SOURCE_DIR}" "$<TARGET_FILE:sbk-edge-validation-only-test-cli>")
set_tests_properties(runtime-lab-process PROPERTIES TIMEOUT 90)

add_executable(sbk-edge-time-config-tests unit/config/time_config_test.cpp)
target_link_libraries(sbk-edge-time-config-tests PRIVATE sbk_edge_build_options sbk::edge::time_config sbk::edge::config
  nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-time-config-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-time-config-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10 LABELS time_config)

add_executable(sbk-edge-time-tests unit/time/time_service_test.cpp)
target_include_directories(sbk-edge-time-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-time-tests PRIVATE sbk_edge_build_options sbk::edge::time sbk::edge::platform_linux nlohmann_json::nlohmann_json GTest::gtest_main)
gtest_discover_tests(sbk-edge-time-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10 LABELS time)

add_executable(sbk-edge-file-input-tests unit/platform/file_input_test.cpp)
target_link_libraries(sbk-edge-file-input-tests PRIVATE sbk_edge_build_options sbk::edge::platform GTest::gtest_main)
gtest_discover_tests(sbk-edge-file-input-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15)

add_executable(sbk-edge-lab-exit-policy-tests unit/runtime/lab_exit_policy_test.cpp)
target_include_directories(sbk-edge-lab-exit-policy-tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/runtime")

target_link_libraries(sbk-edge-lab-exit-policy-tests PRIVATE
  sbk_edge_build_options sbk::edge::runtime_core GTest::gtest_main)

gtest_discover_tests(sbk-edge-lab-exit-policy-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15)

add_executable(sbk-edge-process-output-tests unit/platform/process_output_test.cpp)
target_link_libraries(sbk-edge-process-output-tests PRIVATE
  sbk_edge_build_options sbk::edge::platform_linux GTest::gtest_main)
gtest_discover_tests(sbk-edge-process-output-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15)

add_executable(sbk-edge-ipc-tests unit/ipc/codec_test.cpp unit/ipc/time_compatibility_test.cpp unit/ipc/projection_test.cpp)
target_include_directories(sbk-edge-ipc-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-ipc-tests PRIVATE sbk_edge_build_options sbk::edge::ipc sbk_edge_ipc_wire
  sbk::edge::platform_mock sbk::edge::platform_linux sbk::edge::runtime_core nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-ipc-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-ipc-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30 LABELS ipc)
if(SBK_EDGE_HOST_PROTOC)
  set(ipc_test_protoc "${SBK_EDGE_HOST_PROTOC}")
else()
  set(ipc_test_protoc "$<TARGET_FILE:protobuf::protoc>")
endif()
add_test(NAME ipc-protoc-contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unit/ipc/protoc_contract_test.py"
  "${CMAKE_COMMAND}" "${PROJECT_SOURCE_DIR}" "${ipc_test_protoc}" "${protobuf_VERSION}")
set_tests_properties(ipc-protoc-contract PROPERTIES TIMEOUT 30 LABELS ipc)
add_test(NAME ipc-schema-contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unit/ipc/schema_contract_test.py"
  "${PROJECT_BINARY_DIR}/libs/ipc/generated/runtime-read-v1.descriptor.pb"
  "${PROJECT_SOURCE_DIR}/tests/fixtures/ipc/v1/descriptor.sha256")
set_tests_properties(ipc-schema-contract PROPERTIES TIMEOUT 10 LABELS ipc)
add_test(NAME ipc-toolchain-contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unit/ipc/toolchain_contract_test.py"
  "${PROJECT_SOURCE_DIR}" "${CMAKE_COMMAND}")
set_tests_properties(ipc-toolchain-contract PROPERTIES TIMEOUT 90 LABELS ipc SKIP_RETURN_CODE 77)
add_executable(sbk-edge-ipc-query-tests unit/ipc/query_test.cpp)
target_include_directories(sbk-edge-ipc-query-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit"
  "${PROJECT_SOURCE_DIR}/libs/ipc/transport")
target_link_libraries(sbk-edge-ipc-query-tests PRIVATE sbk_edge_build_options sbk::edge::ipc_transport
  sbk::edge::lab_runtime sbk_edge_cppzmq sbk_edge_ipc_wire GTest::gtest_main)
target_compile_definitions(sbk-edge-ipc-query-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-ipc-query-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  TEST_LIST sbk_edge_query_cases PROPERTIES TIMEOUT 30 LABELS ipc_transport)
# CMake 3.28 GoogleTest flattens a multi-label property list during discovery.
# Apply it after the generated test include, so the TSan preset sees every case.
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/ipc_query_labels.cmake")
add_test(NAME ipc-query-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/ipc_query_test.py"
  "$<TARGET_FILE:sbk-edge-ipc-lab>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(ipc-query-process PROPERTIES TIMEOUT 30 LABELS ipc_transport)
add_executable(sbk-edge-ipc-status-tests unit/ipc/status_state_test.cpp unit/ipc/status_transport_test.cpp)
target_include_directories(sbk-edge-ipc-status-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${PROJECT_SOURCE_DIR}/libs/ipc/transport")
target_link_libraries(sbk-edge-ipc-status-tests PRIVATE sbk_edge_build_options sbk::edge::ipc_transport
  sbk::edge::lab_runtime sbk_edge_cppzmq sbk_edge_ipc_wire GTest::gtest_main)
target_compile_definitions(sbk-edge-ipc-status-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-ipc-status-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  TEST_LIST sbk_edge_status_cases PROPERTIES TIMEOUT 30 LABELS ipc_status)
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/ipc_status_labels.cmake")
add_test(NAME ipc-status-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/ipc_status_test.py"
  "$<TARGET_FILE:sbk-edge-ipc-lab>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(ipc-status-process PROPERTIES TIMEOUT 30 LABELS ipc_status)

add_executable(sbk-edge-web-api-router-tests unit/manager/web_api_router_test.cpp)
target_include_directories(sbk-edge-web-api-router-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-web-api-router-tests PRIVATE sbk_edge_build_options sbk::edge::web_api_router
  sbk::edge::platform_linux sbk::edge::domain nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main Threads::Threads)
sbk_edge_discover_gtest_labels(TARGET sbk-edge-web-api-router-tests TIMEOUT 30 LABELS web_api op04 mx10 rl07 concurrency)

add_executable(sbk-edge-web-spa-assets-tests unit/manager/spa_assets_test.cpp)
target_link_libraries(sbk-edge-web-spa-assets-tests PRIVATE sbk_edge_build_options sbk::edge::web_api_router
  GTest::gtest_main Threads::Threads)
sbk_edge_discover_gtest_labels(TARGET sbk-edge-web-spa-assets-tests TIMEOUT 20 LABELS web_api op05 concurrency)

# Chặng 4B: 5 endpoint vận hành. Luôn build; các ca history chỉ bật khi có adapter (SBK_EDGE_ENABLE_HISTORY_STORAGE=ON).
add_executable(sbk-edge-web-operational-routes-tests unit/manager/web_operational_routes_test.cpp)
target_link_libraries(sbk-edge-web-operational-routes-tests PRIVATE sbk_edge_build_options sbk::edge::web_api_router
  sbk::edge::domain nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main Threads::Threads)
if(TARGET sbk::edge::web_history_adapter)
  target_link_libraries(sbk-edge-web-operational-routes-tests PRIVATE sbk::edge::web_history_adapter)
  target_compile_definitions(sbk-edge-web-operational-routes-tests PRIVATE SBK_EDGE_WEB_HISTORY_TEST=1)
endif()
sbk_edge_discover_gtest_labels(TARGET sbk-edge-web-operational-routes-tests TIMEOUT 60 LABELS web_api op01 concurrency)

if(TARGET sbk_edge_runtime_maintenance_client)
  add_executable(sbk-edge-web-stack-e2e-tests unit/manager/web_stack_e2e_test.cpp)
  target_include_directories(sbk-edge-web-stack-e2e-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
  target_link_libraries(sbk-edge-web-stack-e2e-tests PRIVATE sbk_edge_build_options sbk::edge::web_api_router
    sbk::edge::runtime_maintenance_client sbk::edge::platform_linux sbk::edge::domain nlohmann_json::nlohmann_json
    OpenSSL::Crypto GTest::gtest_main Threads::Threads util)
  sbk_edge_discover_gtest_labels(TARGET sbk-edge-web-stack-e2e-tests TIMEOUT 60 LABELS web_api op06 rl07 concurrency)
endif()
