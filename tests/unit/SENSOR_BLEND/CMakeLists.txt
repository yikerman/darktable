dt_test(SENSOR_BLEND_MODES modes.cc dt_cover)
dt_device_tests(SENSOR_BLEND_MODES)
dt_test(SENSOR_BLEND sensor.cc dt_tiles dt_cache dt_codec dt_style dt_operations dt_input_image TIFF::TIFF)
dt_device_tests(SENSOR_BLEND)
if((DT_RAWSPEED OR DT_LIBRAW) AND EXISTS "${DT_RAW_FIXTURES}/hlrecovery.arw"
   AND EXISTS "${DT_RAW_FIXTURES}/xtransIV.raf")
  add_test(NAME SENSOR_BLEND_camera COMMAND test_SENSOR_BLEND camera "${DT_RAW_FIXTURES}")
endif()
dt_gtk_test(SENSOR_BLEND_PANEL panel.cc dt_darkroom dt_import TIFF::TIFF)
