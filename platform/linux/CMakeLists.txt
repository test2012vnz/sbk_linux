add_library(sbk_edge_platform_linux STATIC src/runtime_identity.cpp src/process_support.cpp src/ipc_host.cpp src/durable_files.cpp src/time_source.cpp)
if(BUILD_TESTING OR SBK_EDGE_ENABLE_CONFIG_OWNER_PRODUCTION)
  target_sources(sbk_edge_platform_linux PRIVATE src/netlink_ipv4.cpp)
endif()
add_library(sbk::edge::platform_linux ALIAS sbk_edge_platform_linux)
add_library(sbk_edge_linux_ethernet STATIC src/netlink_link_observer.cpp src/ethernet_resources.cpp
  src/uart_metadata.cpp src/metadata_path.cpp)
add_library(sbk::edge::linux_ethernet ALIAS sbk_edge_linux_ethernet)
target_include_directories(sbk_edge_linux_ethernet PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_linux_ethernet PUBLIC sbk::edge::platform PRIVATE sbk_edge_build_options)
add_library(sbk_edge_update_staging STATIC src/ota_staging.cpp)
add_library(sbk::edge::update_staging ALIAS sbk_edge_update_staging)
target_link_libraries(sbk_edge_update_staging PUBLIC sbk::edge::platform_linux sbk::edge::update_state
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto)
add_library(sbk_edge_update_verifier STATIC src/release_verifier.cpp)
add_library(sbk::edge::update_verifier ALIAS sbk_edge_update_verifier)
target_link_libraries(sbk_edge_update_verifier PUBLIC sbk::edge::update_staging sbk::edge::update_release
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto)
add_library(sbk_edge_release_files STATIC src/release_files.cpp src/runtime_sources.cpp)
add_library(sbk::edge::release_files ALIAS sbk_edge_release_files)
target_link_libraries(sbk_edge_release_files PUBLIC sbk::edge::update_verifier
  PRIVATE sbk_edge_build_options OpenSSL::Crypto)

add_library(sbk_edge_linux_boot STATIC src/boot_source.cpp src/emmc_boot_state.cpp
  src/emmc_slot_image.cpp src/emmc_inactive_install.cpp)
add_library(sbk::edge::linux_boot ALIAS sbk_edge_linux_boot)
target_link_libraries(sbk_edge_linux_boot PUBLIC sbk::edge::release_files PRIVATE sbk_edge_build_options OpenSSL::Crypto)
target_include_directories(sbk_edge_platform_linux PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_platform_linux PUBLIC sbk::edge::platform sbk::edge::time PRIVATE sbk_edge_build_options)

if(SBK_EDGE_BUILD_VARIANT STREQUAL "development")
  add_library(sbk_edge_confirmation_backend STATIC src/confirmation_backend.cpp)
  add_library(sbk::edge::confirmation_backend ALIAS sbk_edge_confirmation_backend)
  target_link_libraries(sbk_edge_confirmation_backend PUBLIC sbk::edge::platform_linux sbk::edge::update_confirmation_channel
    PRIVATE sbk_edge_build_options)
endif()

if(SBK_EDGE_ENABLE_IPSEC_LAB OR SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION)
  sbk_edge_fetch_dependency(davici)
  # Keep stream frame allocation bounded and avoid process-wide SIGPIPE handling.
  file(READ "${davici_SOURCE_DIR}/davici.c" davici_source)
  set(davici_size "size = ntohl(size);\n\t\tif (!c->pkt.buf)")
  set(davici_send_header "sizeof(size) - req->sent, 0);")
  set(davici_send_body "req->used - (req->sent - sizeof(size)), 0);")
  set(davici_destroy "static void destroy_request(struct davici_request *req)\n{\n\tfree(req->buf);\n\tfree(req);\n}")
  set(davici_disconnect_free "\t\tfree(req->buf);\n\t\tfree(req);")
  set(davici_cancel_free "\tfree(r->buf);\n\tfree(r);")
  set(davici_realloc "\t\tnew = realloc(r->buf, newlen);\n\t\tif (!new)\n\t\t{\n\t\t\tr->err = -errno;\n\t\t\treturn NULL;\n\t\t}\n\t\tr->buf = new;\n\t\tr->allocated = newlen;")
  foreach(anchor IN ITEMS davici_size davici_send_header davici_send_body davici_destroy
      davici_disconnect_free davici_cancel_free davici_realloc)
    string(FIND "${davici_source}" "${${anchor}}" anchor_location)
    if(anchor_location EQUAL -1)
      message(FATAL_ERROR "Recheck davici lab bounds for the pinned source")
    endif()
  endforeach()
  string(REPLACE "${davici_size}"
    "size = ntohl(size);\n\t\tif (size == 0 || size > 512 * 1024) { return -EMSGSIZE; }\n\t\tif (!c->pkt.buf)"
    davici_source "${davici_source}")
  string(REPLACE "${davici_send_header}" "sizeof(size) - req->sent, MSG_NOSIGNAL);"
    davici_source "${davici_source}")
  string(REPLACE "${davici_send_body}" "req->used - (req->sent - sizeof(size)), MSG_NOSIGNAL);"
    davici_source "${davici_source}")
  set(davici_secure_destroy [=[
#ifdef SBK_EDGE_TEST_VICI_CREDENTIAL
static unsigned char test_marker[64];
static size_t test_marker_len;
static unsigned int test_marker_wipes;
static void note_secret_clear(const void *buffer, size_t length)
{
	if (test_marker_len && length >= test_marker_len)
	{
		const unsigned char *bytes = buffer;
		for (size_t i = 0; i <= length - test_marker_len; ++i)
		{
			if (memcmp(bytes + i, test_marker, test_marker_len) == 0)
			{
				test_marker_wipes++;
				break;
			}
		}
	}
}
#endif
static void secure_clear(void *buffer, size_t length)
{
	volatile unsigned char *cursor = buffer;
	while (length--)
	{
		*cursor++ = 0;
	}
}
#ifdef SBK_EDGE_TEST_VICI_CREDENTIAL
void sbk_edge_davici_test_set_marker(const void *data, size_t length)
{
	test_marker_len = 0;
	secure_clear(test_marker, sizeof(test_marker));
	if (length > sizeof(test_marker))
	{
		return;
	}
	if (data && length)
	{
		memcpy(test_marker, data, length);
	}
	test_marker_len = length;
	test_marker_wipes = 0;
}
unsigned int sbk_edge_davici_test_marker_wipes(void)
{
	return test_marker_wipes;
}
void sbk_edge_davici_test_clear_marker(void)
{
	test_marker_len = 0;
	secure_clear(test_marker, sizeof(test_marker));
	test_marker_wipes = 0;
}
#endif
static void destroy_request(struct davici_request *req)
{
	#ifdef SBK_EDGE_TEST_VICI_CREDENTIAL
	note_secret_clear(req->buf, req->used);
	#endif
	secure_clear(req->buf, req->allocated);
	free(req->buf);
	free(req);
}
]=])
  string(REPLACE "${davici_destroy}" "${davici_secure_destroy}"
    davici_source "${davici_source}")
  string(REPLACE "${davici_disconnect_free}" "\t\tdestroy_request(req);"
    davici_source "${davici_source}")
  string(REPLACE "${davici_cancel_free}" "\tdestroy_request(r);"
    davici_source "${davici_source}")
  string(REPLACE "${davici_realloc}"
    "\t\tnew = malloc(newlen);\n\t\tif (!new)\n\t\t{\n\t\t\tr->err = -errno;\n\t\t\treturn NULL;\n\t\t}\n\t\tmemcpy(new, r->buf, r->used);\n#ifdef SBK_EDGE_TEST_VICI_CREDENTIAL\n\t\tnote_secret_clear(r->buf, r->used);\n#endif\n\t\tsecure_clear(r->buf, r->allocated);\n\t\tfree(r->buf);\n\t\tr->buf = new;\n\t\tr->allocated = newlen;"
    davici_source "${davici_source}")
  foreach(anchor IN ITEMS davici_destroy davici_disconnect_free davici_cancel_free davici_realloc)
    string(FIND "${davici_source}" "${${anchor}}" remaining_location)
    if(NOT remaining_location EQUAL -1)
      message(FATAL_ERROR "davici credential cleanup patch did not cover ${anchor}")
    endif()
  endforeach()
  string(FIND "${davici_source}" "secure_clear(req->buf, req->allocated);" cleanup_location)
  if(cleanup_location EQUAL -1)
    message(FATAL_ERROR "davici request cleanup is missing")
  endif()
  set(davici_bounded "${CMAKE_CURRENT_BINARY_DIR}/davici-bounded.c")
  file(GENERATE OUTPUT "${davici_bounded}" CONTENT "${davici_source}")
  if(SBK_EDGE_ENABLE_IPSEC_LAB)
    add_library(sbk_edge_davici_lab SHARED "${davici_bounded}")
    set_target_properties(sbk_edge_davici_lab PROPERTIES OUTPUT_NAME davici SOVERSION 0)
    target_compile_definitions(sbk_edge_davici_lab PRIVATE SBK_EDGE_TEST_VICI_CREDENTIAL)
    add_executable(sbk-edge-vici-version "${davici_SOURCE_DIR}/examples/version.c")
    target_link_libraries(sbk-edge-vici-version PRIVATE sbk_edge_davici_lab)
  else()
    add_library(sbk_edge_davici_lab STATIC "${davici_bounded}")
  endif()
  target_include_directories(sbk_edge_davici_lab SYSTEM PUBLIC "${davici_SOURCE_DIR}")
  add_library(sbk_edge_vici_lab STATIC src/vici_lab.cpp)
  if(SBK_EDGE_ENABLE_IPSEC_LAB)
    target_compile_definitions(sbk_edge_vici_lab PUBLIC SBK_EDGE_TEST_VICI_CREDENTIAL)
  endif()
  target_link_libraries(sbk_edge_vici_lab PUBLIC sbk::edge::platform_linux nlohmann_json::nlohmann_json
    PRIVATE sbk_edge_build_options sbk_edge_davici_lab)
endif()
