if(sbk_edge_query_cases)
  set_tests_properties(${sbk_edge_query_cases} PROPERTIES LABELS "ipc_transport;concurrency")
endif()
