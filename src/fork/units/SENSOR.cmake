add_library(dt_sensor STATIC ${DT_SRC}/develop/render/sensor.cc)
target_link_libraries(dt_sensor PUBLIC dt_input_image dt_prepare dt_point
  PRIVATE dt_operations dt_demosaic PkgConfig::LCMS2 dt_hl_rawprepare_u16_cpu
          dt_hl_rawprepare_float_cpu dt_hl_temperature_cpu dt_hl_reorient_cpu dt_hl_primaries_cpu dt_hl_scharr_cpu)
dt_test(SENSOR ${DT_TESTS}/SENSOR/bayer.cc dt_sensor TIFF::TIFF)
