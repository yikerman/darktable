dt_test(HIGHLIGHTS_LINEAR linear.cc dt_tiles dt_cache dt_codec dt_dng dt_operations)
dt_device_tests(HIGHLIGHTS_LINEAR)
target_compile_definitions(test_HIGHLIGHTS_LINEAR PRIVATE
  DT_TEST_RAWSPEED=$<BOOL:${DT_RAWSPEED}> DT_TEST_LIBRAW=$<BOOL:${DT_LIBRAW}>)
