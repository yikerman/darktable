add_library(dt_file STATIC ${DT_SRC}/imageio/edited_export.cc)
target_link_libraries(dt_file PUBLIC dt_pin dt_frame dt_input_image PRIVATE TIFF::TIFF)
dt_test(FILE ${DT_TESTS}/FILE/delivery.cc dt_file TIFF::TIFF)
