dt_test(DEVICE chain.cc)
dt_device_kernels(test_DEVICE exposure blend_threshold blend_scene histogram_rgb)
target_link_options(test_DEVICE PRIVATE "-Wl,--wrap=halide_device_sync_global" "-Wl,--wrap=halide_device_release")
dt_device_tests(DEVICE)
if("opencl" IN_LIST DT_GPUS)
  add_test(NAME DEVICE_unavailable COMMAND test_DEVICE opencl unavailable)
  set_tests_properties(DEVICE_unavailable PROPERTIES RESOURCE_LOCK gpu
    ENVIRONMENT "HL_OCL_PLATFORM_NAME=darktable-missing-platform")
endif()
