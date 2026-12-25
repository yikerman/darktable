dt_test(RAW_FILES originals.cc dt_tiles dt_input_image dt_operations TIFF::TIFF)
target_compile_definitions(test_RAW_FILES PRIVATE
  DT_TEST_RAWSPEED=$<BOOL:${DT_RAWSPEED}> DT_TEST_LIBRAW=$<BOOL:${DT_LIBRAW}>)
if(EXISTS "${DT_RAW_FIXTURES}/mire1.cr2" AND EXISTS "${DT_RAW_FIXTURES}/hlrecovery.arw")
  add_test(NAME RAW_FILES_camera COMMAND test_RAW_FILES "${DT_RAW_FIXTURES}")
endif()
