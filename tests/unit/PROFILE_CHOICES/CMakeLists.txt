dt_test(PROFILE_CHOICES profiles.cc dt_tiles dt_camera_profile dt_operations dt_codec dt_input_image TIFF::TIFF)
if((DT_RAWSPEED OR DT_LIBRAW) AND EXISTS "${DT_RAW_FIXTURES}/mire1.cr2")
  add_test(NAME PROFILE_CHOICES_camera COMMAND test_PROFILE_CHOICES "${DT_RAW_FIXTURES}/mire1.cr2")
endif()
