dt_test(SURFACES_OBJECT feedback.cc dt_restore)
target_compile_definitions(test_SURFACES_OBJECT PRIVATE DT_NETWORKS="${CMAKE_CURRENT_SOURCE_DIR}")

dt_test(SURFACES_OBJECT_BOUNDARY boundary.cc dt_object_refine)
