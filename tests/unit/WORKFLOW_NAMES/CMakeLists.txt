dt_test(WORKFLOW_NAMES commands.cc dt_commands TIFF::TIFF)
if((DT_RAWSPEED OR DT_LIBRAW) AND EXISTS "${DT_RAW_FIXTURES}/mire1.cr2")
  add_test(NAME WORKFLOW_NAMES_camera COMMAND test_WORKFLOW_NAMES "${DT_RAW_FIXTURES}/mire1.cr2")
endif()
