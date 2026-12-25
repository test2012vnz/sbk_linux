# Use the relocated Horus R1 Buildroot SDK. Environment inputs also reach the
# nested CMake configure for the ZeroMQ ExternalProject.
set(_horus_sdk "$ENV{SBK_HORUS_R1_SDK}")
set(_horus_rootfs "$ENV{SBK_HORUS_R1_ROOTFS}")
set(_horus_qemu "$ENV{SBK_HORUS_R1_QEMU}")
set(_horus_sdk_toolchain "${_horus_sdk}/share/buildroot/toolchainfile.cmake")
set(_horus_sysroot "${_horus_sdk}/aarch64-buildroot-linux-gnu/sysroot")
set(_horus_loader "${_horus_rootfs}/lib/ld-linux-aarch64.so.1")

if(NOT IS_ABSOLUTE "${_horus_sdk}" OR NOT EXISTS "${_horus_sdk_toolchain}"
    OR NOT EXISTS "${_horus_sdk}/bin/aarch64-buildroot-linux-gnu-g++"
    OR NOT IS_DIRECTORY "${_horus_sysroot}")
  message(FATAL_ERROR "SBK_HORUS_R1_SDK_REQUIRED: set SBK_HORUS_R1_SDK to the relocated Horus R1 Buildroot SDK")
endif()
if(NOT IS_ABSOLUTE "${_horus_rootfs}" OR NOT EXISTS "${_horus_loader}")
  message(FATAL_ERROR "SBK_HORUS_R1_ROOTFS_REQUIRED: set SBK_HORUS_R1_ROOTFS to the matching extracted R1 rootfs")
endif()
if(NOT IS_ABSOLUTE "${_horus_qemu}" OR NOT EXISTS "${_horus_qemu}" OR IS_DIRECTORY "${_horus_qemu}")
  message(FATAL_ERROR "SBK_HORUS_R1_QEMU_REQUIRED: set SBK_HORUS_R1_QEMU to the host qemu-aarch64 executable")
endif()

file(REAL_PATH "${_horus_sdk_toolchain}" _horus_sdk_toolchain)
file(REAL_PATH "${_horus_sysroot}" _horus_sysroot)
include("${_horus_sdk_toolchain}")
if(NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64" OR NOT CMAKE_SYSROOT STREQUAL _horus_sysroot)
  message(FATAL_ERROR "SBK_HORUS_R1_SYSROOT_MISMATCH: use the AArch64 sysroot supplied by the R1 SDK")
endif()
set(ENV{PKG_CONFIG_LIBDIR} "${CMAKE_SYSROOT}/usr/lib/pkgconfig:${CMAKE_SYSROOT}/usr/share/pkgconfig")
set(ENV{PKG_CONFIG_PATH} "")

# The explicit loader keeps absolute paths used by the application in the lab
# namespace. Only target libraries are looked up in the supplied rootfs.
set(CMAKE_CROSSCOMPILING_EMULATOR "${_horus_qemu};-cpu;cortex-a53;-L;/nonexistent;${_horus_loader};--library-path;${_horus_rootfs}/lib:${_horus_rootfs}/usr/lib")

# Drogon's UUID discovery needs the target paths when invoked outside Buildroot.
set(UUID_INCLUDE_DIR "${CMAKE_SYSROOT}/usr/include/uuid" CACHE PATH "Horus R1 libuuid headers")
set(UUID_LIBRARY "${CMAKE_SYSROOT}/usr/lib/libuuid.so" CACHE FILEPATH "Horus R1 libuuid")
set(ZLIB_INCLUDE_DIR "${CMAKE_SYSROOT}/usr/include" CACHE PATH "Horus R1 zlib headers")
set(ZLIB_LIBRARY_RELEASE "${CMAKE_SYSROOT}/usr/lib/libz.so" CACHE FILEPATH "Horus R1 zlib")
