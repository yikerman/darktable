# Catalog API tests: darktable started without GUI on an in-memory library,
# as darktable-cli does, with a few integration test images imported. They
# call the src/common/ catalog functions directly, in milliseconds.
set(DT_TEST_IMAGES "${CMAKE_SOURCE_DIR}/src/tests/integration/images")

if(EXISTS "${DT_TEST_IMAGES}/mire1.cr2")
  set(catalog_tests test_catalog_basics test_catalog_film test_catalog_metadata
                    test_catalog_presets test_catalog_styles test_catalog_tags test_catalog_filter test_catalog_preview)
  list(APPEND catalog_tests test_catalog_raster test_catalog_conversion test_catalog_regions
                            test_catalog_chroma test_catalog_analysis test_catalog_delivery test_catalog_document
                            test_catalog_overlay test_catalog_halide)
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
  add_dependencies(test_catalog_overlay overlay exposure colorin colorout gamma finalscale)
  add_dependencies(test_catalog_raster rasterfile crop exposure globaltonemap rawprepare)
  add_dependencies(test_catalog_conversion exposure levels demosaic)
  add_dependencies(test_catalog_regions exposure demosaicscale)
  add_dependencies(test_catalog_chroma channelmixerrgb temperature rawprepare highlights invert)
  add_dependencies(test_catalog_document exposure rawprepare lens colorout flip cacorrect
                    colortransfer denoiseprofile demosaic demosaicscale finalscale)
  add_dependencies(test_catalog_analysis exposure globaltonemap flip scalepixels crop ashift lens lut3d
                    hazeremoval colorreconstruct filmicrgb retouch diffuse
                    denoiseprofile hotpixels atrous zonesystem highlights demosaic rasterfile borders enlargecanvas spots)
  add_dependencies(test_catalog_delivery colorin exposure agx sigmoid colorout colorzones colorbalancergb
                    satcurvergb colorequal retouch rawoverexposed)
  add_dependencies(test_catalog_halide exposure colorin channelmixerrgb sigmoid sharpen grain colorcontrast colortransfer)
  foreach(suite IN ITEMS test_catalog_halide test_catalog_overlay test_catalog_conversion test_catalog_regions
                         test_catalog_analysis test_catalog_delivery test_catalog_preview test_catalog_raster)
    add_test(NAME ${suite}_${DT_GPU} COMMAND ${suite} ${DT_GPU})
    set_tests_properties(${suite}_${DT_GPU} PROPERTIES SKIP_RETURN_CODE 77)
  endforeach()
  if(TARGET test_catalog_watermark)
    add_dependencies(test_catalog_watermark watermark)
  endif()
else()
  message(WARNING "catalog tests disabled: integration test images missing (git submodule)")
endif()
