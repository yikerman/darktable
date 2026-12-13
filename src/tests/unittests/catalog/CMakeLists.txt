# Catalog API tests: darktable started without GUI on an in-memory library,
# as darktable-cli does, with a few integration test images imported. They
# call the src/common/ catalog functions directly, in milliseconds.
set(DT_TEST_IMAGES "${CMAKE_SOURCE_DIR}/src/tests/integration/images")

if(EXISTS "${DT_TEST_IMAGES}/mire1.cr2")
  set(catalog_tests test_catalog_basics test_catalog_film test_catalog_metadata
                    test_catalog_presets test_catalog_styles test_catalog_tags test_catalog_filter test_catalog_preview)
  list(APPEND catalog_tests test_catalog_raster test_catalog_conversion)
  if(TARGET watermark)
    list(APPEND catalog_tests test_catalog_watermark)
  endif()
  foreach(suite IN LISTS catalog_tests)
    add_cmocka_test(${suite}
                    SOURCES ${suite}.c catalog_fixture.c
                    LINK_LIBRARIES lib_darktable cmocka)
    target_compile_definitions(${suite} PRIVATE
      DT_TEST_DATADIR="${CMAKE_BINARY_DIR}/share/darktable"
      DT_TEST_MODULEDIR="${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR}/darktable"
      DT_TEST_IMAGES="${DT_TEST_IMAGES}")
    if(WIN32)
      _copy_required_library(${suite} lib_darktable)
    endif(WIN32)
  endforeach()
  add_dependencies(test_catalog_preview exposure gamma)
  add_dependencies(test_catalog_raster rasterfile crop exposure)
  add_dependencies(test_catalog_conversion exposure levels)
  if(USE_OPENCL)
    add_test(NAME test_catalog_conversion_opencl COMMAND test_catalog_conversion --opencl)
    set_tests_properties(test_catalog_conversion_opencl PROPERTIES SKIP_RETURN_CODE 77)
  endif()
  if(TARGET test_catalog_watermark)
    add_dependencies(test_catalog_watermark watermark)
  endif()
else()
  message(WARNING "catalog tests disabled: integration test images missing (git submodule)")
endif()
