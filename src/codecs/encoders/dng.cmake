add_library(dt_dng STATIC encoders/dng.cc)
target_link_libraries(dt_dng PUBLIC dt_grid dt_camera_facts dt_queue PRIVATE TIFF::TIFF)
