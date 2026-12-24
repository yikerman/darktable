dt_operation(bilateral KERNELS bilateral_direct copy_window permutohedral_project permutohedral_splat
             permutohedral_blur permutohedral_slice)
if(BUILD_TESTING)
  dt_test(OP_bilateral ${DT_TESTS}/OP_bilateral/values.cc dt_tiles dt_operations dt_codec
          dt_hl_permutohedral_project_cpu)
  foreach(backend IN LISTS DT_GPUS)
    add_test(NAME OP_bilateral_${backend} COMMAND test_OP_bilateral ${backend})
    set_tests_properties(OP_bilateral_${backend} PROPERTIES RESOURCE_LOCK gpu)
  endforeach()
  if(BUILD_DESKTOP)
    dt_gtk_test(OP_bilateral_PANEL ${DT_TESTS}/OP_bilateral/panel.cc dt_panels)
  endif()
endif()
