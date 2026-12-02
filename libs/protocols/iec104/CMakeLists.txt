string(JSON upstream_version GET "${SBK_EDGE_DEPENDENCY_LOCK}" dependencies lib60870 version)
string(JSON upstream_url GET "${SBK_EDGE_DEPENDENCY_LOCK}" dependencies lib60870 url)
string(JSON upstream_hash GET "${SBK_EDGE_DEPENDENCY_LOCK}" dependencies lib60870 sha256)
set(upstream_archive "${PROJECT_SOURCE_DIR}/.cache/dependencies/lib60870-${upstream_version}.tar.gz")
if(NOT EXISTS "${upstream_archive}")
  set(upstream_archive "${upstream_url}")
endif()
FetchContent_Declare(iec104_upstream URL "${upstream_archive}" URL_HASH "SHA256=${upstream_hash}"
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Populate(iec104_upstream)
set(upstream "${iec104_upstream_SOURCE_DIR}/lib60870-C")

# Scope the generic upstream flags and exclude its install rules from the gateway.
set(BUILD_HAL ON)
set(BUILD_COMMON ON)
set(BUILD_EXAMPLES OFF)
set(BUILD_TESTS OFF)
add_subdirectory("${upstream}" "${iec104_upstream_BINARY_DIR}" EXCLUDE_FROM_ALL SYSTEM)

# CS104_Slave_create allocates a MasterConnection for every compiled slot.
target_compile_definitions(lib60870 PRIVATE CONFIG_CS104_MAX_CLIENT_CONNECTIONS=4)

if(SBK_EDGE_ENABLE_SANITIZERS)
  target_compile_options(lib60870 PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
elseif(SBK_EDGE_ENABLE_THREAD_SANITIZER)
  target_compile_options(lib60870 PRIVATE -fsanitize=thread -fno-omit-frame-pointer -g)
endif()

add_library(sbk_edge_iec104 STATIC src/evn_monitoring.cpp src/evn_control.cpp)
add_library(sbk::edge::iec104 ALIAS sbk_edge_iec104)
target_include_directories(sbk_edge_iec104 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(sbk_edge_iec104 SYSTEM PUBLIC
  "${upstream}/src/inc/api" "${upstream}/src/hal/inc" "${upstream}/src/common/inc")
target_link_libraries(sbk_edge_iec104 PUBLIC sbk::edge::northbound sbk::edge::control lib60870 PRIVATE sbk_edge_build_options)
target_compile_features(sbk_edge_iec104 PUBLIC cxx_std_20)

if(SBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB)
  include("${PROJECT_SOURCE_DIR}/cmake/SqliteArchiveDependency.cmake")
  find_package(Threads REQUIRED)
  add_library(sbk_edge_iec104_archive STATIC src/evn_archive_store.cpp src/evn_archive_catalog.cpp)
  add_library(sbk::edge::iec104_archive ALIAS sbk_edge_iec104_archive)
  target_link_libraries(sbk_edge_iec104_archive PUBLIC sbk::edge::iec104 Threads::Threads
    PRIVATE sbk::edge::sqlite_archive sbk_edge_build_options)
endif()
