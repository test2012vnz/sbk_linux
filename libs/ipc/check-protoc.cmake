if(EXPECTED_SHA256)
  file(SHA256 "${PROTOC}" actual_hash)
  if(NOT actual_hash STREQUAL EXPECTED_SHA256)
    message(FATAL_ERROR "SBK_EDGE_HOST_PROTOC_HASH_MISMATCH")
  endif()
endif()
execute_process(COMMAND "${PROTOC}" --version OUTPUT_VARIABLE actual_version
  RESULT_VARIABLE result OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 10)
# Root lock uses the release version (e.g. 36.2); C++ runtime carries its language
# major (e.g. 7.36.2). Both come from exactly the same locked source release.
if(NOT result EQUAL 0 OR NOT actual_version STREQUAL "libprotoc ${EXPECTED_VERSION}")
  message(FATAL_ERROR "SBK_EDGE_PROTOC_VERSION_MISMATCH: generator must match locked runtime")
endif()
