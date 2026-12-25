"""Exercise real configure gates and module dependency graphs, without a bypass."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SOURCE = Path(sys.argv[1]).resolve()
PARENT_BUILD = Path(sys.argv[2]).resolve()
CMAKE = sys.argv[3]
COMPILER = sys.argv[4]
sys.argv = [sys.argv[0]]
TEMP_ROOT = PARENT_BUILD / "variant-tests"
TEMP_ROOT.mkdir(exist_ok=True)


class BuildVariantTest(unittest.TestCase):
    def configure(self, source, build, *arguments):
        return subprocess.run(
            [CMAKE, "-S", str(source), "-B", str(build), "-G", "Ninja",
             f"-DCMAKE_CXX_COMPILER={COMPILER}", *arguments],
            capture_output=True, text=True, timeout=45, check=False)

    def assert_rejected(self, marker, *arguments):
        with tempfile.TemporaryDirectory(dir=TEMP_ROOT, prefix="gate-") as temporary:
            build = Path(temporary) / "build"
            result = self.configure(SOURCE, build, *arguments)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(marker, result.stdout + result.stderr)
            self.assertFalse((build / "build.ninja").exists())
            self.assertFalse((build / "_deps").exists(), "Gate must run before fetching dependencies")
            self.assertFalse((build / "apps/runtime/sbk-edge-runtime").exists())

    def test_invalid_variant_is_not_a_development_fallback(self):
        self.assert_rejected("SBK_EDGE_INVALID_VARIANT", "-DSBK_EDGE_BUILD_VARIANT=prodution")

    def test_cross_production_is_rejected_before_dependencies(self):
        self.assert_rejected("SBK_EDGE_PRODUCTION_UNAVAILABLE", "-DSBK_EDGE_BUILD_VARIANT=production",
                             "-DBUILD_TESTING=OFF", "-DCMAKE_SYSTEM_NAME=Linux", "-DCMAKE_SYSTEM_PROCESSOR=aarch64")

    def test_production_cannot_enable_tests(self):
        self.assert_rejected("SBK_EDGE_PRODUCTION_TESTS", "-DSBK_EDGE_BUILD_VARIANT=production",
                             "-DBUILD_TESTING=ON")

    def test_production_cannot_enable_sanitizers(self):
        self.assert_rejected("SBK_EDGE_PRODUCTION_SANITIZERS", "-DSBK_EDGE_BUILD_VARIANT=production",
                             "-DBUILD_TESTING=OFF", "-DSBK_EDGE_ENABLE_SANITIZERS=ON")

    def test_production_cannot_enable_thread_sanitizer(self):
        self.assert_rejected("SBK_EDGE_PRODUCTION_SANITIZERS", "-DSBK_EDGE_BUILD_VARIANT=production",
                             "-DBUILD_TESTING=OFF", "-DSBK_EDGE_ENABLE_THREAD_SANITIZER=ON")

    def test_sanitizers_require_separate_builds(self):
        self.assert_rejected("SBK_EDGE_SANITIZER_CONFLICT", "-DSBK_EDGE_ENABLE_SANITIZERS=ON",
                             "-DSBK_EDGE_ENABLE_THREAD_SANITIZER=ON")

    def test_production_preset_rejects_lab_components_before_dependencies(self):
        with tempfile.TemporaryDirectory(dir=TEMP_ROOT, prefix="preset-") as temporary:
            build = Path(temporary) / "build"
            result = subprocess.run(
                [CMAKE, "--preset", "linux-production-check", "-S", str(SOURCE), "-B", str(build),
                 f"-DCMAKE_CXX_COMPILER={COMPILER}", "-DSBK_EDGE_ENABLE_LINUX_PORTS_LAB=ON"],
                cwd=SOURCE, capture_output=True, text=True, timeout=45, check=False)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("SBK_EDGE_PRODUCTION_UNSUPPORTED_COMPONENT", result.stdout + result.stderr)
            self.assertFalse((build / "build.ninja").exists())
            self.assertFalse((build / "_deps").exists())

    def test_actual_modules_exclude_lab_mock_and_executable_in_production_graph(self):
        with tempfile.TemporaryDirectory(dir=TEMP_ROOT, prefix="graph-") as temporary:
            harness = Path(temporary)
            # Core/config/time/update/crypto/build dependencies are stubs. Import the
            # actual platform/runtime modules to inspect their production branch.
            # The fully linked and installed artifact is exercised separately.
            (harness / "CMakeLists.txt").write_text('''
cmake_minimum_required(VERSION 3.25)
project(variant_graph LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(SBK_EDGE_BUILD_VARIANT production)
add_library(sbk_edge_build_options INTERFACE)
add_library(graph_domain INTERFACE)
add_library(sbk::edge::domain ALIAS graph_domain)
add_library(graph_config INTERFACE)
add_library(sbk::edge::config ALIAS graph_config)
add_library(graph_runtime_ipc INTERFACE)
add_library(sbk::edge::ipc_transport ALIAS graph_runtime_ipc)
add_library(graph_time INTERFACE)
add_library(sbk::edge::time ALIAS graph_time)
add_library(graph_update_state INTERFACE)
add_library(sbk::edge::update_state ALIAS graph_update_state)
add_library(graph_update_release INTERFACE)
add_library(sbk::edge::update_release ALIAS graph_update_release)
add_library(graph_crypto INTERFACE)
add_library(OpenSSL::Crypto ALIAS graph_crypto)
add_library(graph_json INTERFACE)
add_library(nlohmann_json::nlohmann_json ALIAS graph_json)
add_subdirectory("${SBK_EDGE_TEST_SOURCE}/platform" platform)
add_subdirectory("${SBK_EDGE_TEST_SOURCE}/apps/runtime" runtime)
foreach(forbidden sbk_edge_platform_mock sbk::edge::platform_mock sbk_edge_lab_runtime sbk::edge::lab_runtime sbk-edge-runtime)
  if(TARGET ${forbidden})
    message(FATAL_ERROR "Forbidden production target: ${forbidden}")
  endif()
endforeach()
if(NOT TARGET sbk::edge::runtime_core)
  message(FATAL_ERROR "Shared core missing")
endif()
if(NOT TARGET sbk-edge-runtime-production OR NOT TARGET sbk::edge::linux_ethernet)
  message(FATAL_ERROR "Production entrypoint or backend missing")
endif()
get_target_property(core_links sbk_edge_runtime_core LINK_LIBRARIES)
get_target_property(core_sources sbk_edge_runtime_core SOURCES)
file(WRITE "${CMAKE_BINARY_DIR}/core-graph.txt" "${core_links}\\n${core_sources}\\n")
''', encoding="utf-8")
            build = harness / "build"
            result = self.configure(harness, build, f"-DSBK_EDGE_TEST_SOURCE={SOURCE}")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            graph = (build / "core-graph.txt").read_text()
            self.assertIn("sbk::edge::platform", graph)
            self.assertIn("runtime_core.cpp", graph)
            self.assertNotIn("mock", graph)
            self.assertNotIn("platform_linux", graph)
            ninja = (build / "build.ninja").read_text()
            self.assertNotIn("lab_runtime.cpp", ninja)
            self.assertNotIn("mock_resource_catalog.cpp", ninja)
            self.assertNotIn("apps/runtime/main.cpp", ninja)
            self.assertIn("production_main.cpp", ninja)
            self.assertIn("netlink_link_observer.cpp", ninja)


if __name__ == "__main__":
    unittest.main()
