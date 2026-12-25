if(NOT TARGET jsoncpp_static)
  message(FATAL_ERROR "The locked JsonCpp static target must be configured first")
endif()
set(jsoncpp_FOUND TRUE)
