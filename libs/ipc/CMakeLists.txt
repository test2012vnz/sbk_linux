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
add_library(sbk_edge_ipc_wire STATIC ${ipc_generated_sources})
target_include_directories(sbk_edge_ipc_wire SYSTEM PUBLIC "${ipc_generated}")
target_link_libraries(sbk_edge_ipc_wire PUBLIC protobuf::libprotobuf)
target_compile_features(sbk_edge_ipc_wire PUBLIC cxx_std_20)
if(SBK_EDGE_ENABLE_SANITIZERS)
  target_compile_options(sbk_edge_ipc_wire PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(sbk_edge_ipc_wire PRIVATE -fsanitize=address,undefined)
elseif(SBK_EDGE_ENABLE_THREAD_SANITIZER)
  target_compile_options(sbk_edge_ipc_wire PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
  target_link_options(sbk_edge_ipc_wire PRIVATE -fsanitize=thread)
endif()

add_library(sbk_edge_ipc STATIC src/codec.cpp src/validation.cpp src/time.cpp src/compatibility.cpp src/projection.cpp)
add_library(sbk::edge::ipc ALIAS sbk_edge_ipc)
target_include_directories(sbk_edge_ipc PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(sbk_edge_ipc SYSTEM PRIVATE "${protobuf_SOURCE_DIR}/src"
  "${protobuf_SOURCE_DIR}/third_party/utf8_range")
target_link_libraries(sbk_edge_ipc PUBLIC sbk::edge::domain
  PRIVATE sbk_edge_build_options sbk_edge_ipc_wire sbk::edge::runtime_core)
target_compile_features(sbk_edge_ipc PUBLIC cxx_std_20)
find_package(Threads REQUIRED)
include("${PROJECT_SOURCE_DIR}/cmake/ZeroMqDependencies.cmake")
add_subdirectory(transport)
