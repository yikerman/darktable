add_library(dt_object_refine STATIC object_refine.cc)
target_link_libraries(dt_object_refine PUBLIC dt_buffer PRIVATE dt_hl_copy_window_cpu)
dt_device_kernels(dt_object_refine object_spatial object_bilateral object_spatial_splat object_bilateral_splat
                  object_spatial_slice object_bilateral_slice object_blur object_posterior)
