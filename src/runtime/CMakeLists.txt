add_library(dt_budget STATIC lifetime.cc)
target_link_libraries(dt_budget PUBLIC dt_queue dt_buffer)

add_library(dt_device STATIC device.cc)
target_link_libraries(dt_device PUBLIC dt_budget PRIVATE dt_halide_runtime)
foreach(backend IN LISTS DT_GPUS)
  string(TOUPPER "${backend}" name)
  target_compile_definitions(dt_device PRIVATE "DT_DEVICE_${name}=1")
endforeach()

add_library(dt_point STATIC point.cc)
target_link_libraries(dt_point PUBLIC dt_buffer dt_device PRIVATE dt_target PkgConfig::LCMS2)
dt_device_kernels(dt_point primaries clip_gamut rgb_to_lab lab_to_rgb)

add_library(dt_cover STATIC coverage.cc masks/draw.cc)
target_link_libraries(dt_cover PUBLIC dt_buffer dt_point dt_shape)
dt_device_kernels(dt_cover blend_fill blend_opacity blend_raw blend_scene blend_threshold blend_mask_rgb blend_mask_lab
                  mask_value_lab mask_value_rgb mask_combine mask_tone mask_blur mask_feather mask_ellipse mask_gradient mask_stroke
                  scharr detail_mask)

find_path(POTRACE_INCLUDE_DIR NAMES potracelib.h REQUIRED)
find_library(POTRACE_LIBRARY NAMES potrace libpotrace REQUIRED)
add_library(dt_mask_resize STATIC mask_resize.cc)
target_include_directories(dt_mask_resize PRIVATE "${POTRACE_INCLUDE_DIR}")
target_link_libraries(dt_mask_resize PUBLIC dt_cover PRIVATE dt_hl_mask_bitmap_cpu "${POTRACE_LIBRARY}")
dt_device_kernels(dt_mask_resize mask_offset)

add_library(dt_spatial STATIC spatial.cc)
target_link_libraries(dt_spatial PUBLIC dt_grid dt_device)
dt_device_kernels(dt_spatial reorient resample copy_window)

add_library(dt_camera_profile STATIC camera.cc camera_profile.cc)
target_link_libraries(dt_camera_profile PUBLIC dt_grid dt_point dt_order PkgConfig::LCMS2 PRIVATE dt_input_image)
dt_device_kernels(dt_camera_profile dng_look table_input table_output lab_to_rgb hdr_to_hdr sdr_to_rgb)

add_library(dt_analysis STATIC analysis.cc)
target_link_libraries(dt_analysis PUBLIC dt_request dt_spatial PRIVATE dt_point dt_hl_histogram_raw_cpu
  dt_hl_histogram_raw_float_cpu dt_hl_raw_quantile_cpu)
dt_device_kernels(dt_analysis picker_blur picker_summary picker_lch_summary histogram_grey histogram_rgb histogram_lab waveform_rgb waveform_lab
                  rgblevels_measure rgblevels_measure_norm)

add_library(dt_frame STATIC frame_output.cc delivery.cc)
target_link_libraries(dt_frame PUBLIC dt_prepare dt_point PRIVATE dt_input_image dt_output_tags PkgConfig::LCMS2
  dt_hl_display_gamut_cpu
  dt_hl_mask_display_cpu dt_hl_mask_range_cpu dt_hl_frame_rgb_cpu dt_hl_hdr_to_hdr_cpu dt_hl_gamut_flags_cpu dt_hl_restore_alpha_cpu
  dt_hl_device_summary_cpu dt_hl_gamut_plane_cpu dt_hl_gamut_warning_cpu dt_hl_ink_fraction_cpu dt_hl_pack_u8_cpu dt_hl_pack_u16_cpu)

# runs the kernel of a registered operation. dt_operations provides them
add_library(dt_operation_runner STATIC operation.cc)
target_link_libraries(dt_operation_runner PUBLIC dt_fields dt_device dt_target dt_grid)

add_library(dt_cpu STATIC evaluate.cc photo.cc warnings.cc)
target_link_libraries(dt_cpu PUBLIC dt_prepare dt_point dt_cover dt_operation_runner dt_analysis dt_spatial dt_frame
  PRIVATE dt_input_image dt_material dt_camera_profile dt_hl_raw_warning_cpu)
dt_device_kernels(dt_cpu scharr sensor_codes)

add_library(dt_tiles STATIC tiles.cc)
target_link_libraries(dt_tiles PUBLIC dt_cpu dt_budget PRIVATE dt_hl_copy_window_cpu)

add_library(dt_cache STATIC cache.cc)
target_link_libraries(dt_cache PUBLIC dt_cpu dt_budget PRIVATE dt_hl_copy_window_cpu)

add_library(dt_dispatch STATIC dispatch.cc)
target_link_libraries(dt_dispatch PUBLIC dt_tiles dt_cache dt_device)

dt_fragments()
