# not an operation_kernel: the runtime calls it, see dt_layer_exceptions
add_library(dt_demosaic STATIC process.cc)
target_link_libraries(dt_demosaic PUBLIC dt_grid dt_device dt_fields dt_prepare)
dt_device_kernels(dt_demosaic demosaic_ppg demosaic_rcd demosaic_amaze demosaic_lmmse
                  demosaic_vng demosaic_linear demosaic_markesteijn demosaic_markesteijn3 demosaic_fdc
                  demosaic_passthrough demosaic_box demosaic_smooth demosaic_mix demosaic_green_full
                  demosaic_green_local scharr detail_mask capture_radius capture_prepare capture_prepare_auto
                  capture_step capture_result dng_gain_map)
dt_panel("${CMAKE_CURRENT_SOURCE_DIR}/panel.cc" dt_demosaic)
