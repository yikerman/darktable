add_library(dt_demosaic STATIC ${DT_SRC}/develop/operations/demosaic/process.cc)
target_link_libraries(dt_demosaic PUBLIC dt_input_image dt_device dt_fields)
dt_device_kernels(dt_demosaic demosaic_ppg demosaic_rcd demosaic_amaze demosaic_lmmse
                  demosaic_vng demosaic_linear demosaic_markesteijn demosaic_markesteijn3 demosaic_fdc
                  demosaic_passthrough demosaic_box demosaic_smooth demosaic_mix demosaic_green_full
                  demosaic_green_local scharr detail_mask capture_radius capture_prepare capture_prepare_auto
                  capture_step capture_result dng_gain_map)
if(BUILD_DESKTOP)
  target_sources(dt_panels PRIVATE ${DT_SRC}/develop/operations/demosaic/panel.cc)
  target_link_libraries(dt_panels PRIVATE dt_demosaic)
endif()
if(BUILD_TESTING)
  dt_test(OP_demosaic ${DT_TESTS}/OP_demosaic/reconstruct.cc dt_demosaic dt_tiles dt_codec TIFF::TIFF)
  foreach(device IN LISTS DT_GPUS)
    add_test(NAME OP_demosaic_${device} COMMAND test_OP_demosaic ${device})
    set_tests_properties(OP_demosaic_${device} PROPERTIES RESOURCE_LOCK gpu)
  endforeach()
endif()
if(BUILD_DESKTOP)
  dt_gtk_test(OP_demosaic_PANEL ${DT_TESTS}/OP_demosaic/panel.cc dt_darkroom dt_library TIFF::TIFF)
endif()
