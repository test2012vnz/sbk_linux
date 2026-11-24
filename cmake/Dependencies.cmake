include(FetchContent)
include("${CMAKE_CURRENT_LIST_DIR}/CompilerPolicy.cmake")
file(READ "${PROJECT_SOURCE_DIR}/dependencies.lock.json" SBK_EDGE_DEPENDENCY_LOCK)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/dependencies.lock.json")
string(JSON SBK_EDGE_LOCK_VERSION GET "${SBK_EDGE_DEPENDENCY_LOCK}" schema_version)
if(NOT SBK_EDGE_LOCK_VERSION EQUAL 1)
  message(FATAL_ERROR "Unsupported dependency lock schema")
endif()
string(JSON SBK_EDGE_OPENSSL_MIN_VERSION GET "${SBK_EDGE_DEPENDENCY_LOCK}"
  system_dependencies openssl_crypto api_min_version)

function(sbk_edge_fetch_dependency name)
  string(JSON dep_version GET "${SBK_EDGE_DEPENDENCY_LOCK}" dependencies ${name} version)
  string(JSON dep_url GET "${SBK_EDGE_DEPENDENCY_LOCK}" dependencies ${name} url)
  string(JSON dep_hash GET "${SBK_EDGE_DEPENDENCY_LOCK}" dependencies ${name} sha256)
  string(LENGTH "${dep_hash}" hash_length)
  if(NOT hash_length EQUAL 64 OR NOT dep_hash MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "Invalid SHA-256 for ${name}")
  endif()
  set(cached_archive "${PROJECT_SOURCE_DIR}/.cache/dependencies/${name}-${dep_version}.tar.gz")
  if(EXISTS "${cached_archive}")
    set(dep_url "${cached_archive}")
  endif()
  FetchContent_Declare(${name}
    URL "${dep_url}"
    URL_HASH "SHA256=${dep_hash}"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(${name})
  set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
  set(${name}_VERSION "${dep_version}" PARENT_SCOPE)
endfunction()

set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
set(JSON_VALIDATOR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(JSON_VALIDATOR_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(JSON_VALIDATOR_INSTALL OFF CACHE BOOL "" FORCE)
set(JSON_VALIDATOR_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(SPDLOG_INSTALL OFF CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)

sbk_edge_fetch_dependency(nlohmann_json)
sbk_edge_fetch_dependency(json_schema_validator)
sbk_edge_fetch_dependency(spdlog)

# Codec dependencies use only locked archives. Upstream must not fetch a
# different Abseil or silently pair generated C++ with a system runtime.
function(sbk_edge_codec_dependencies)
if(SBK_EDGE_ENABLE_SANITIZERS)
  # Protobuf/Abseil headers select sanitizer-dependent message globals/layout.
  # Instrument the entire ABI boundary, not only the generated/application TUs.
  set(codec_dependency_sanitizers "address,undefined")
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # GCC PR71962 prevents Abseil's constexpr function-pointer tables from
    # compiling under UBSan: https://github.com/abseil/abseil-cpp/issues/1634
    # Keep ASan (required for ABI consistency) throughout dependencies. Project
    # codec/generated code retain both ASan and UBSan; no ignorelist is used.
    set(codec_dependency_sanitizers "address")
  endif()
  string(APPEND CMAKE_CXX_FLAGS " -fsanitize=${codec_dependency_sanitizers} -fno-omit-frame-pointer")
  string(APPEND CMAKE_C_FLAGS " -fsanitize=${codec_dependency_sanitizers} -fno-omit-frame-pointer")
elseif(SBK_EDGE_ENABLE_THREAD_SANITIZER)
  string(APPEND CMAKE_CXX_FLAGS " -fsanitize=thread -fno-omit-frame-pointer")
  string(APPEND CMAKE_C_FLAGS " -fsanitize=thread -fno-omit-frame-pointer")
endif()
set(ABSL_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(ABSL_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ABSL_PROPAGATE_CXX_STD ON CACHE BOOL "" FORCE)
set(ABSL_USE_SYSTEM_INCLUDES ON CACHE BOOL "" FORCE)
sbk_edge_fetch_dependency(abseil)
set(protobuf_INSTALL OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_CONFORMANCE OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(protobuf_WITH_ZLIB OFF CACHE BOOL "" FORCE)
set(protobuf_LOCAL_DEPENDENCIES_ONLY ON CACHE BOOL "" FORCE)
set(protobuf_FORCE_FETCH_DEPENDENCIES OFF CACHE BOOL "" FORCE)
sbk_edge_fetch_dependency(protobuf)
string(JSON SBK_EDGE_PROTOBUF_CPP_VERSION GET "${SBK_EDGE_DEPENDENCY_LOCK}"
  dependencies protobuf cpp_runtime_version)
if(NOT protobuf_VERSION_STRING STREQUAL SBK_EDGE_PROTOBUF_CPP_VERSION)
  # FetchContent's project scope does not export this variable on every CMake
  # version; inspect the pinned source version instead of a system package.
  file(STRINGS "${protobuf_SOURCE_DIR}/CMakeLists.txt" protobuf_version_line
    REGEX "^set\\(protobuf_VERSION_STRING ")
  if(NOT protobuf_version_line STREQUAL "set(protobuf_VERSION_STRING \"${SBK_EDGE_PROTOBUF_CPP_VERSION}\")")
    message(FATAL_ERROR "SBK_EDGE_PROTOBUF_VERSION_MISMATCH")
  endif()
endif()
set(protobuf_SOURCE_DIR "${protobuf_SOURCE_DIR}" PARENT_SCOPE)
set(protobuf_VERSION "${protobuf_VERSION}" PARENT_SCOPE)
set(abseil_SOURCE_DIR "${abseil_SOURCE_DIR}" PARENT_SCOPE)
set(abseil_VERSION "${abseil_VERSION}" PARENT_SCOPE)
endfunction()
sbk_edge_codec_dependencies()
# cppzmq is pinned for G0.3.3. Codec targets do not consume ZeroMQ headers or
# populate/link that transport dependency in G0.3.2B.
install(FILES "${nlohmann_json_SOURCE_DIR}/LICENSE.MIT"
  DESTINATION share/licenses/sbk-edge-linux/nlohmann_json COMPONENT Runtime)
install(FILES "${json_schema_validator_SOURCE_DIR}/LICENSE"
  DESTINATION share/licenses/sbk-edge-linux/json_schema_validator COMPONENT Runtime)
install(FILES "${spdlog_SOURCE_DIR}/LICENSE"
  DESTINATION share/licenses/sbk-edge-linux/spdlog COMPONENT Runtime)
if(BUILD_TESTING)
  sbk_edge_fetch_dependency(googletest)
endif()
