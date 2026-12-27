dt_test(NEURAL_HDR hdr.cc dt_hdr_merge dt_dng dt_input_image TIFF::TIFF)

set(graph "${PROJECT_SOURCE_DIR}/tests/unit/GTK_PLUGINS/models/test-multiply-dynamic/model.onnx")
set(fixture "${CMAKE_CURRENT_BINARY_DIR}/fixture")
file(MAKE_DIRECTORY "${fixture}/scale")
configure_file("${graph}" "${fixture}/scale/model.onnx" COPYONLY)
file(WRITE "${fixture}/scale/config.json" [=[{"id":"scale","task":"denoise","version":"3","license":"CC0"}]=])
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf scale.dtmodel --format=zip scale
  WORKING_DIRECTORY "${fixture}" COMMAND_ERROR_IS_FATAL ANY)
dt_test(NEURAL_MODELS models.cc dt_ai)
target_compile_definitions(test_NEURAL_MODELS PRIVATE DT_TEST_AI=$<BOOL:${USE_AI}>
  DT_GRAPH="${graph}" DT_PACKAGE="${fixture}/scale.dtmodel")

dt_test(NEURAL_INFERENCE inference.cc dt_restore)
target_compile_definitions(test_NEURAL_INFERENCE PRIVATE DT_NETWORKS="${CMAKE_CURRENT_SOURCE_DIR}")

dt_test(NEURAL jobs.cc dt_derived dt_library_jobs TIFF::TIFF)
target_compile_definitions(test_NEURAL PRIVATE DT_NETWORKS="${CMAKE_CURRENT_SOURCE_DIR}")

if(BUILD_DESKTOP)
  dt_gtk_test(NEURAL_PANEL panel.cc dt_derived TIFF::TIFF)
  dt_desktop(test_NEURAL_PANEL)
  target_compile_definitions(test_NEURAL_PANEL PRIVATE DT_NETWORKS="${CMAKE_CURRENT_SOURCE_DIR}")
  dt_gtk_run(NEURAL_PANEL_XTRANS $<TARGET_FILE:test_NEURAL_PANEL> xtrans)
  dt_gtk_run(NEURAL_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_NEURAL_PANEL>)
endif()

dt_test(NEURAL_CONTOURS contours.cc dt_mask_resize)

if(BUILD_DESKTOP)
  dt_gtk_test(NEURAL_OBJECT object.cc dt_restore TIFF::TIFF)
  dt_desktop(test_NEURAL_OBJECT)
  target_compile_definitions(test_NEURAL_OBJECT PRIVATE DT_NETWORKS="${CMAKE_CURRENT_SOURCE_DIR}")
  dt_gtk_run(NEURAL_OBJECT_2X env GDK_SCALE=2 $<TARGET_FILE:test_NEURAL_OBJECT>)
endif()

dt_test(NEURAL_DNG dng.cc dt_dng dt_input_image PkgConfig::EXIV2 TIFF::TIFF)
target_compile_definitions(test_NEURAL_DNG PRIVATE DT_TEST_CAMERA=$<OR:$<BOOL:${DT_RAWSPEED}>,$<BOOL:${DT_LIBRAW}>>)
if(EXISTS "${DT_RAW_FIXTURES}/mire1-xtrans.raf")
  add_test(NAME NEURAL_DNG_camera COMMAND test_NEURAL_DNG "${DT_RAW_FIXTURES}/mire1-xtrans.raf")
endif()

dt_test(NEURAL_RAW raw.cc dt_derived TIFF::TIFF)
target_compile_definitions(test_NEURAL_RAW PRIVATE DT_NETWORKS="${CMAKE_CURRENT_SOURCE_DIR}")

if(USE_AI AND (DT_RAWSPEED OR DT_LIBRAW) AND EXISTS "${DT_RAW_FIXTURES}/bayer4.crw"
    AND EXISTS "${DT_RAW_FIXTURES}/mire1.cr2" AND EXISTS "${DT_RAW_FIXTURES}/mire1-xtrans.raf")
  dt_test(NEURAL_RAW_camera camera.cc dt_derived)
  target_compile_definitions(test_NEURAL_RAW_camera PRIVATE DT_NETWORKS="${CMAKE_CURRENT_SOURCE_DIR}"
    DT_CAMERA_FIXTURES="${DT_RAW_FIXTURES}")
endif()
