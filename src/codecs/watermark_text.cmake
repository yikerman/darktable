pkg_check_modules(PANGO REQUIRED IMPORTED_TARGET pango)
add_library(dt_watermark_text STATIC watermark_text.cc)
target_link_libraries(dt_watermark_text PUBLIC dt_source dt_variables PRIVATE PkgConfig::PANGO)
