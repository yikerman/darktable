dt_test(WATERMARK_ART art.cc dt_watermark_text dt_watermark_art PNG::PNG dt_hl_cairo_over_cpu)
target_compile_definitions(test_WATERMARK_ART PRIVATE DT_WATERMARKS="${PROJECT_SOURCE_DIR}/data/watermarks")
