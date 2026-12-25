add_library(dt_budget STATIC lifetime.cc)
target_link_libraries(dt_budget PUBLIC dt_queue dt_buffer)

add_library(dt_device STATIC device.cc)
target_link_libraries(dt_device PUBLIC dt_budget PRIVATE dt_halide_runtime)
foreach(backend IN LISTS DT_GPUS)
  string(TOUPPER "${backend}" name)
  target_compile_definitions(dt_device PRIVATE "DT_DEVICE_${name}=1")
endforeach()

add_library(dt_point STATIC point.cc)
target_link_libraries(dt_point PUBLIC dt_buffer dt_field)
dt_device_kernels(dt_point exposure colorcontrast rgb_to_lab lab_to_rgb)

add_library(dt_cover STATIC coverage.cc masks/draw.cc)
target_link_libraries(dt_cover PUBLIC dt_buffer dt_point dt_shape)
dt_device_kernels(dt_cover blend_fill blend_opacity blend_scene blend_threshold blend_mask_rgb blend_mask_lab
                  blend_display blend_lab
                  mask_combine mask_tone mask_blur mask_feather mask_ellipse mask_gradient mask_stroke
                  scharr detail_mask)

add_library(dt_spatial STATIC spatial.cc)
target_link_libraries(dt_spatial PUBLIC dt_grid dt_cover PRIVATE dt_hl_reorient_cpu dt_hl_resample_cpu)

add_library(dt_support STATIC support.cc)
target_link_libraries(dt_support PUBLIC dt_spatial)
dt_device_kernels(dt_support blurs_convolve clone_patch seeded_noise)

add_library(dt_analysis STATIC analysis.cc)
target_link_libraries(dt_analysis PUBLIC dt_request PRIVATE
  dt_hl_histogram_raw_cpu dt_hl_raw_quantile_cpu dt_hl_picker_summary_cpu
  dt_hl_histogram_rgb_cpu dt_hl_histogram_lab_cpu dt_hl_waveform_rgb_cpu dt_hl_waveform_lab_cpu)

add_library(dt_secondary STATIC secondary.cc)
target_link_libraries(dt_secondary PUBLIC dt_prepare dt_point PRIVATE dt_hl_overlay_cpu)

add_library(dt_frame STATIC frame_output.cc delivery.cc)
target_link_libraries(dt_frame PUBLIC dt_prepare dt_point PRIVATE dt_input_image dt_output_tags PkgConfig::LCMS2
  dt_hl_frame_rgb_cpu dt_hl_hdr_to_hdr_cpu dt_hl_gamut_flags_cpu dt_hl_restore_alpha_cpu
  dt_hl_ink_fraction_cpu dt_hl_sigmoid_ratio_cpu dt_hl_pack_u8_cpu dt_hl_pack_u16_cpu)

# runs the kernel of a registered operation. dt_operations provides them
add_library(dt_operation_runner STATIC operation.cc)
target_link_libraries(dt_operation_runner PUBLIC dt_fields dt_device dt_target dt_grid)

add_library(dt_sensor STATIC sensor.cc)
target_link_libraries(dt_sensor PUBLIC dt_grid dt_prepare dt_point
  PRIVATE dt_operation_runner dt_demosaic PkgConfig::LCMS2 dt_hl_rawprepare_u16_cpu
          dt_hl_rawprepare_float_cpu dt_hl_temperature_cpu dt_hl_reorient_cpu dt_hl_primaries_cpu dt_hl_scharr_cpu)

add_library(dt_cpu STATIC evaluate.cc photo.cc)
target_link_libraries(dt_cpu PUBLIC dt_prepare dt_point dt_cover dt_secondary dt_sensor dt_analysis dt_support dt_frame
  PRIVATE dt_input_image dt_material dt_operation_runner dt_demosaic)

add_library(dt_tiles STATIC tiles.cc)
target_link_libraries(dt_tiles PUBLIC dt_cpu dt_budget PRIVATE dt_demosaic dt_hl_copy_window_cpu)

add_library(dt_cache STATIC cache.cc)
target_link_libraries(dt_cache PUBLIC dt_cpu dt_budget PRIVATE dt_hl_copy_window_cpu)

add_library(dt_dispatch STATIC dispatch.cc)
target_link_libraries(dt_dispatch PUBLIC dt_tiles dt_cache dt_device)

dt_fragments()
