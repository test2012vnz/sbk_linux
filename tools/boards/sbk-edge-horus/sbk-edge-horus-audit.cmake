# Measurement-only use of the board SDK; no change to the BSP toolchain.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(SBK_AUDIT_SDK "$ENV{SBK_AUDIT_SDK}" CACHE PATH "Read-only Buildroot host/SDK root")
set(SBK_AUDIT_QEMU "$ENV{SBK_AUDIT_QEMU}" CACHE FILEPATH "Host qemu-aarch64-static")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES SBK_AUDIT_SDK SBK_AUDIT_QEMU)
if(NOT EXISTS "${SBK_AUDIT_SDK}/share/buildroot/toolchainfile.cmake" OR NOT EXISTS "${SBK_AUDIT_QEMU}")
  message(FATAL_ERROR "SBK footprint audit requires the board SDK and explicit host QEMU")
endif()
include("${SBK_AUDIT_SDK}/share/buildroot/toolchainfile.cmake")
set(CMAKE_CROSSCOMPILING_EMULATOR "${SBK_AUDIT_QEMU};-L;${CMAKE_SYSROOT}")
# Explicit flags: SDK defaults otherwise replace Release optimization with -Os.
set(CMAKE_C_FLAGS_RELEASE "-O3 -DNDEBUG" CACHE STRING "Measurement Release C flags" FORCE)
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG" CACHE STRING "Measurement Release C++ flags" FORCE)
