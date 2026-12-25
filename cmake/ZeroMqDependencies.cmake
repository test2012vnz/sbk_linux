include(ExternalProject)
if(SBK_EDGE_HORUS_PL10_STAGE AND
   (BUILD_TESTING OR NOT CMAKE_CROSSCOMPILING
    OR NOT CMAKE_TOOLCHAIN_FILE STREQUAL "${PROJECT_SOURCE_DIR}/cmake/toolchains/horus-r1.cmake"))
  message(FATAL_ERROR "The Horus PL10 staging preset requires the R1 toolchain with tests disabled.")
endif()
set(sodium_cross_env)
set(sodium_triplets)
set(zmq_cross_args)
if(CMAKE_CROSSCOMPILING)
  if(NOT SBK_EDGE_ENABLE_QEMU_ARM64 OR (NOT BUILD_TESTING AND NOT SBK_EDGE_HORUS_PL10_STAGE)
      OR SBK_EDGE_ENABLE_IPSEC_LAB
      OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64"
      OR NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL "x86_64"
      OR NOT CMAKE_TOOLCHAIN_FILE OR NOT CMAKE_SYSROOT OR NOT CMAKE_CROSSCOMPILING_EMULATOR)
    message(FATAL_ERROR "SBK_EDGE_QUERY_TRANSPORT_NATIVE_ONLY: cross-build requires the ARM64 QEMU lab toolchain and explicit opt-in")
  endif()
  set(sodium_cross_env "AR=${CMAKE_AR}" "RANLIB=${CMAKE_RANLIB}" "LDFLAGS=--sysroot=${CMAKE_SYSROOT}")
  set(sodium_triplets --build=x86_64-pc-linux-gnu --host=aarch64-linux-gnu)
  set(zmq_cross_args "-DCMAKE_TOOLCHAIN_FILE:FILEPATH=${CMAKE_TOOLCHAIN_FILE}" -DWITH_LIBBSD=OFF)
endif()
# C/C++ are selected and checked before FetchContent in CompilerPolicy.cmake.
foreach(dep IN ITEMS libzmq libsodium cppzmq)
  string(JSON dep_version GET "${SBK_EDGE_DEPENDENCY_LOCK}" dependencies ${dep} version)
  string(JSON dep_url GET "${SBK_EDGE_DEPENDENCY_LOCK}" dependencies ${dep} url)
  string(JSON dep_hash GET "${SBK_EDGE_DEPENDENCY_LOCK}" dependencies ${dep} sha256)
  set(archive "${PROJECT_SOURCE_DIR}/.cache/dependencies/${dep}-${dep_version}.tar.gz")
  if(NOT EXISTS "${archive}")
    set(archive "${dep_url}")
  endif()
  FetchContent_Declare(transport_${dep} URL "${archive}" URL_HASH "SHA256=${dep_hash}" DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_Populate(transport_${dep})
endforeach()
find_program(SBK_EDGE_MAKE make REQUIRED)
set(sodium_prefix "${CMAKE_BINARY_DIR}/transport-private/sodium")
set(zmq_prefix "${CMAKE_BINARY_DIR}/transport-private/zmq")
file(MAKE_DIRECTORY "${sodium_prefix}/include" "${zmq_prefix}/include")
set(transport_flags "-O1 -g -fPIC")
if(SBK_EDGE_ENABLE_SANITIZERS)
  string(APPEND transport_flags " -fsanitize=address,undefined -fno-omit-frame-pointer")
elseif(SBK_EDGE_ENABLE_THREAD_SANITIZER)
  string(APPEND transport_flags " -fsanitize=thread -fno-omit-frame-pointer")
endif()
set(sodium_flags "${transport_flags}")
if(CMAKE_CROSSCOMPILING)
  string(APPEND sodium_flags " --sysroot=${CMAKE_SYSROOT}")
endif()
set(sodium_configure_env "")
if(SBK_EDGE_ENABLE_SANITIZERS AND CMAKE_C_COMPILER_ID STREQUAL "GNU"
   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
  # The pinned Salsa20 AVX-512 implementation crashes during CURVE HELLO in
  # the GCC ASan/UBSan build. Its pragma probe can pass without -mavx512f,
  # so also undefine the feature after Autoconf's DEFS, retaining AVX2.
  set(sodium_configure_env "ax_cv_check_cflags___mavx512f=no")
  string(APPEND sodium_flags " -UHAVE_AVX512FINTRIN_H")
endif()
ExternalProject_Add(sbk_edge_sodium_build
  SOURCE_DIR "${transport_libsodium_SOURCE_DIR}" BINARY_DIR "${CMAKE_BINARY_DIR}/transport-sodium-build"
  DOWNLOAD_COMMAND "" UPDATE_COMMAND ""
  CONFIGURE_COMMAND "${CMAKE_COMMAND}" -E chdir <SOURCE_DIR> sh autogen.sh -sb
    COMMAND "${CMAKE_COMMAND}" -E env "CC=${CMAKE_C_COMPILER}" "CFLAGS=${sodium_flags}"
      ${sodium_configure_env} ${sodium_cross_env} <SOURCE_DIR>/configure ${sodium_triplets}
      --prefix=${sodium_prefix} --disable-shared --enable-static --disable-opt --disable-dependency-tracking
  BUILD_COMMAND "${SBK_EDGE_MAKE}" -j4 INSTALL_COMMAND "${SBK_EDGE_MAKE}" install
  BUILD_BYPRODUCTS "${sodium_prefix}/lib/libsodium.a")
ExternalProject_Add(sbk_edge_zmq_build DEPENDS sbk_edge_sodium_build
  SOURCE_DIR "${transport_libzmq_SOURCE_DIR}" BINARY_DIR "${CMAKE_BINARY_DIR}/transport-zmq-build"
  DOWNLOAD_COMMAND "" UPDATE_COMMAND ""
  CMAKE_ARGS -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_INSTALL_PREFIX=${zmq_prefix} -DCMAKE_INSTALL_LIBDIR=lib
    ${zmq_cross_args}
    -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER} -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
    "-DCMAKE_C_FLAGS=${transport_flags}" "-DCMAKE_CXX_FLAGS=${transport_flags}"
    -DENABLE_DRAFTS=OFF -DENABLE_CURVE=ON -DWITH_LIBSODIUM=ON -DWITH_LIBSODIUM_STATIC=ON
    -DSODIUM_INCLUDE_DIRS=${sodium_prefix}/include -DSODIUM_LIBRARIES=${sodium_prefix}/lib/libsodium.a
    -DBUILD_SHARED=OFF -DBUILD_STATIC=ON -DBUILD_TESTS=OFF -DWITH_PERF_TOOL=OFF
  BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --parallel 4
  INSTALL_COMMAND "${CMAKE_COMMAND}" --install <BINARY_DIR>
  BUILD_BYPRODUCTS "${zmq_prefix}/lib/libzmq.a")
add_library(sbk_edge_sodium STATIC IMPORTED GLOBAL)
set_target_properties(sbk_edge_sodium PROPERTIES IMPORTED_LOCATION "${sodium_prefix}/lib/libsodium.a"
  INTERFACE_INCLUDE_DIRECTORIES "${sodium_prefix}/include")
add_dependencies(sbk_edge_sodium sbk_edge_sodium_build)
add_library(sbk_edge_zmq STATIC IMPORTED GLOBAL)
set_target_properties(sbk_edge_zmq PROPERTIES IMPORTED_LOCATION "${zmq_prefix}/lib/libzmq.a"
  INTERFACE_INCLUDE_DIRECTORIES "${zmq_prefix}/include" INTERFACE_LINK_LIBRARIES "sbk_edge_sodium;Threads::Threads")
add_dependencies(sbk_edge_zmq sbk_edge_zmq_build)
add_library(sbk_edge_cppzmq INTERFACE)
target_include_directories(sbk_edge_cppzmq SYSTEM INTERFACE "${transport_cppzmq_SOURCE_DIR}")
target_link_libraries(sbk_edge_cppzmq INTERFACE sbk_edge_zmq)
