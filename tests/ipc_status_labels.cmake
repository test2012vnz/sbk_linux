if(sbk_edge_status_cases)
  set_tests_properties(${sbk_edge_status_cases} PROPERTIES LABELS "ipc_status;concurrency")
endif()
