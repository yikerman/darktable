add_library(dt_dng STATIC encoders/dng.cc)
target_link_libraries(dt_dng PUBLIC dt_grid dt_camera_facts dt_queue PRIVATE TIFF::TIFF PkgConfig::EXIV2
  dt_input_image dt_encoders dt_hl_ppm_rgb_cpu dt_hl_ai_thumbnail_cpu)
