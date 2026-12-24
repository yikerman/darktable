dt_halide_kernels(${DT_SRC}/halide/histogram.cc raw_quantile waveform_rgb waveform_lab)
dt_halide_kernels(${DT_SRC}/halide/picker.cc picker_summary)

add_library(dt_analysis STATIC ${DT_SRC}/develop/render/analysis.cc)
target_link_libraries(dt_analysis PUBLIC dt_input_image dt_request PRIVATE
  dt_hl_histogram_raw_cpu dt_hl_raw_quantile_cpu dt_hl_picker_summary_cpu
  dt_hl_histogram_rgb_cpu dt_hl_histogram_lab_cpu dt_hl_waveform_rgb_cpu dt_hl_waveform_lab_cpu)
dt_test(MEASURE ${DT_TESTS}/MEASURE/analysis.cc dt_analysis dt_prepare TIFF::TIFF)
