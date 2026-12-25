set(ipc_schema_root "${PROJECT_SOURCE_DIR}/schemas/ipc")
set(ipc_generated "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${ipc_generated}")
set(SBK_EDGE_HOST_PROTOC "" CACHE FILEPATH "Trusted host protoc for cross-build or reuse of the same locked source build")
set(SBK_EDGE_HOST_PROTOC_SHA256 "" CACHE STRING "SHA-256 of the explicitly supplied host protoc")
if(SBK_EDGE_HOST_PROTOC)
  file(SHA256 "${SBK_EDGE_HOST_PROTOC}" host_protoc_hash)
  if(NOT host_protoc_hash STREQUAL SBK_EDGE_HOST_PROTOC_SHA256)
    message(FATAL_ERROR "SBK_EDGE_HOST_PROTOC_HASH_MISMATCH")
  endif()
  set(ipc_protoc "${SBK_EDGE_HOST_PROTOC}")
  set(ipc_protoc_dependency "${SBK_EDGE_HOST_PROTOC}")
elseif(CMAKE_CROSSCOMPILING)
  message(FATAL_ERROR "SBK_EDGE_HOST_PROTOC_REQUIRED: cross-build needs a verified host tool from the locked release")
else()
  set(ipc_protoc "$<TARGET_FILE:protobuf::protoc>")
  set(ipc_protoc_dependency protobuf::protoc)
endif()
set(ipc_schemas common/v1/header.proto runtime_read/v1/runtime_read.proto)
set(ipc_generated_sources "${ipc_generated}/common/v1/header.pb.cc" "${ipc_generated}/runtime_read/v1/runtime_read.pb.cc")
set(ipc_generated_headers "${ipc_generated}/common/v1/header.pb.h" "${ipc_generated}/runtime_read/v1/runtime_read.pb.h")
add_custom_command(OUTPUT ${ipc_generated_sources} ${ipc_generated_headers} "${ipc_generated}/runtime-read-v1.descriptor.pb"
  COMMAND "${CMAKE_COMMAND}" "-DPROTOC=${ipc_protoc}" "-DEXPECTED_VERSION=${protobuf_VERSION}"
    "-DEXPECTED_SHA256=${SBK_EDGE_HOST_PROTOC_SHA256}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/check-protoc.cmake"
  COMMAND "${ipc_protoc}" "--proto_path=${ipc_schema_root}" "--cpp_out=${ipc_generated}"
    "--descriptor_set_out=${ipc_generated}/runtime-read-v1.descriptor.pb" --include_imports ${ipc_schemas}
  DEPENDS ${ipc_protoc_dependency} "${CMAKE_CURRENT_SOURCE_DIR}/check-protoc.cmake"
    "${ipc_schema_root}/common/v1/header.proto" "${ipc_schema_root}/runtime_read/v1/runtime_read.proto"
  WORKING_DIRECTORY "${ipc_schema_root}" VERBATIM)
add_library(sbk_edge_ipc_common_wire STATIC "${ipc_generated}/common/v1/header.pb.cc")
add_library(sbk_edge_ipc_wire STATIC "${ipc_generated}/runtime_read/v1/runtime_read.pb.cc")
target_include_directories(sbk_edge_ipc_common_wire SYSTEM PUBLIC "${ipc_generated}")
target_link_libraries(sbk_edge_ipc_common_wire PUBLIC protobuf::libprotobuf)
target_include_directories(sbk_edge_ipc_wire SYSTEM PUBLIC "${ipc_generated}")
target_link_libraries(sbk_edge_ipc_wire PUBLIC sbk_edge_ipc_common_wire)

add_library(sbk_edge_ipc_clock STATIC src/time.cpp)
target_include_directories(sbk_edge_ipc_clock PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_ipc_clock PRIVATE sbk_edge_build_options PUBLIC sbk::edge::domain sbk::edge::northbound)
add_library(sbk_edge_ipc STATIC src/codec.cpp src/validation.cpp src/compatibility.cpp src/projection.cpp)
target_link_libraries(sbk_edge_ipc PUBLIC sbk_edge_ipc_clock)
add_library(sbk::edge::ipc ALIAS sbk_edge_ipc)
target_include_directories(sbk_edge_ipc PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(sbk_edge_ipc SYSTEM PRIVATE "${protobuf_SOURCE_DIR}/src"
  "${protobuf_SOURCE_DIR}/third_party/utf8_range")
target_link_libraries(sbk_edge_ipc PUBLIC sbk::edge::domain
  PRIVATE sbk_edge_build_options sbk_edge_ipc_wire sbk::edge::runtime_core)
target_compile_features(sbk_edge_ipc PUBLIC cxx_std_20)
find_package(Threads REQUIRED)
include("${PROJECT_SOURCE_DIR}/cmake/ZeroMqDependencies.cmake")
set(manager_proto manager_config/v1/manager_config.proto)
add_custom_command(OUTPUT "${ipc_generated}/manager_config/v1/manager_config.pb.cc"
    "${ipc_generated}/manager_config/v1/manager_config.pb.h" "${ipc_generated}/manager-config-v1.descriptor.pb"
  COMMAND "${CMAKE_COMMAND}" "-DPROTOC=${ipc_protoc}" "-DEXPECTED_VERSION=${protobuf_VERSION}"
    "-DEXPECTED_SHA256=${SBK_EDGE_HOST_PROTOC_SHA256}" -P "${CMAKE_CURRENT_SOURCE_DIR}/check-protoc.cmake"
  COMMAND "${ipc_protoc}" "--proto_path=${ipc_schema_root}" "--cpp_out=${ipc_generated}"
    "--descriptor_set_out=${ipc_generated}/manager-config-v1.descriptor.pb" --include_imports ${manager_proto}
  DEPENDS ${ipc_protoc_dependency} "${CMAKE_CURRENT_SOURCE_DIR}/check-protoc.cmake"
    "${ipc_schema_root}/${manager_proto}" "${ipc_schema_root}/common/v1/header.proto"
  WORKING_DIRECTORY "${ipc_schema_root}" VERBATIM)
add_library(sbk_edge_manager_config_wire STATIC "${ipc_generated}/manager_config/v1/manager_config.pb.cc")
target_include_directories(sbk_edge_manager_config_wire SYSTEM PUBLIC "${ipc_generated}")
target_link_libraries(sbk_edge_manager_config_wire PUBLIC sbk_edge_ipc_common_wire)
foreach(ipc_wire_target IN ITEMS sbk_edge_ipc_common_wire sbk_edge_ipc_wire sbk_edge_manager_config_wire)
  target_compile_features(${ipc_wire_target} PUBLIC cxx_std_20)
  # Instrument generated code without applying hand-written source warnings to protoc output.
  if(SBK_EDGE_ENABLE_SANITIZERS)
    target_compile_options(${ipc_wire_target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
  elseif(SBK_EDGE_ENABLE_THREAD_SANITIZER)
    target_compile_options(${ipc_wire_target} PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
  endif()
endforeach()
add_library(sbk_edge_manager_config STATIC manager_config/codec.cpp manager_config/projection.cpp
  manager_config/credential_bundle.cpp)
add_library(sbk::edge::manager_config ALIAS sbk_edge_manager_config)
target_include_directories(sbk_edge_manager_config PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(sbk_edge_manager_config SYSTEM PRIVATE "${protobuf_SOURCE_DIR}/src"
  "${protobuf_SOURCE_DIR}/third_party/utf8_range")
target_link_libraries(sbk_edge_manager_config PUBLIC sbk::edge::domain sbk::edge::config sbk::edge::northbound sbk::edge::time PRIVATE sbk_edge_build_options
  sbk_edge_manager_config_wire nlohmann_json::nlohmann_json OpenSSL::Crypto)
add_subdirectory(transport)

if(SBK_EDGE_BUILD_VARIANT STREQUAL "production")
  foreach(dep IN ITEMS protobuf abseil)
    install(FILES "${${dep}_SOURCE_DIR}/LICENSE"
      DESTINATION "share/licenses/sbk-edge-linux/${dep}" COMPONENT Runtime)
  endforeach()
  foreach(dep IN ITEMS libzmq libsodium cppzmq)
    install(FILES "${transport_${dep}_SOURCE_DIR}/LICENSE"
      DESTINATION "share/licenses/sbk-edge-linux/${dep}" COMPONENT Runtime)
  endforeach()
endif()
