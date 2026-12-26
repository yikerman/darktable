dt_test(FUJI_GEOMETRY superccd.cc dt_tiles dt_operations dt_input_image dt_file PkgConfig::EXIV2)
target_compile_definitions(test_FUJI_GEOMETRY PRIVATE
  DT_TEST_RAWSPEED=$<BOOL:${DT_RAWSPEED}> DT_TEST_LIBRAW=$<BOOL:${DT_LIBRAW}>)
dt_device_tests(FUJI_GEOMETRY)
