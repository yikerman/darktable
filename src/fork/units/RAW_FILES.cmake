if(BUILD_TESTING)
  dt_test(RAW_FILES ${DT_TESTS}/RAW_FILES/originals.cc dt_cpu TIFF::TIFF)
  target_compile_definitions(test_RAW_FILES PRIVATE
    DT_TEST_RAWSPEED=$<BOOL:${DT_RAWSPEED}> DT_TEST_LIBRAW=$<BOOL:${DT_LIBRAW}>)
  set(DT_RAW_FIXTURES "${DT_SRC}/tests/integration/images" CACHE PATH "Directory of RAW integration originals")
  if(EXISTS "${DT_RAW_FIXTURES}/mire1.cr2" AND EXISTS "${DT_RAW_FIXTURES}/hlrecovery.arw")
    add_test(NAME RAW_FILES_camera COMMAND test_RAW_FILES "${DT_RAW_FIXTURES}")
  endif()
endif()
