pkg_check_modules(RSVG REQUIRED IMPORTED_TARGET librsvg-2.0>=2.52 cairo)
add_library(dt_watermark_art STATIC watermark.cc)
target_link_libraries(dt_watermark_art PUBLIC dt_source dt_grid PRIVATE PkgConfig::RSVG PNG::PNG)
