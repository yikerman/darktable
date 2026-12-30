if(BUILD_DESKTOP)
  dt_test(DISPLAY_HANDOFF lookup.cc dt_native)
  set_tests_properties(DISPLAY_HANDOFF PROPERTIES TIMEOUT 20)
endif()
