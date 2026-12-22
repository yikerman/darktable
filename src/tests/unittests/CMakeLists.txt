function(dt_add_gpu_tests)
  foreach(suite IN LISTS ARGN)
    foreach(gpu IN LISTS DT_GPUS)
      add_test(NAME ${suite}_${gpu} COMMAND ${suite} ${gpu})
      set_tests_properties(${suite}_${gpu} PROPERTIES SKIP_RETURN_CODE 77)
    endforeach()
  endforeach()
endfunction()

add_subdirectory(catalog)
add_subdirectory(common)
add_subdirectory(hdr)
add_subdirectory(iop)
add_subdirectory(masks)
add_subdirectory(util)

if(USE_AI)
  add_subdirectory(ai)
endif(USE_AI)

if(USE_MCP)
  add_subdirectory(mcp)
endif(USE_MCP)

if(USE_LUA)
  add_subdirectory(lua)
endif(USE_LUA)

add_cmocka_test(test_sample
                SOURCES test_sample.c
                LINK_LIBRARIES cmocka)

# Windows: main-method requires the wrapper provided by lib-darktable
if(WIN32)
    target_link_libraries(test_sample PRIVATE lib_darktable)
    _copy_required_library(test_sample lib_darktable)
endif(WIN32)

# OpenCL device selection on simulated systems. The test supplies the Halide
# hooks and #includes the implementation to reset its state.
if("opencl" IN_LIST DT_GPUS)
  add_cmocka_test(test_halide_opencl
                  SOURCES test_halide_opencl.c
                  LINK_LIBRARIES lib_darktable cmocka)
  if(WIN32)
    _copy_required_library(test_halide_opencl lib_darktable)
  endif(WIN32)
endif()

# HDR exposure-bracket auto-alignment. Calls the public dt_hdr_alignment_* API
# exported from lib_darktable (which carries the OpenCV-linked objects); the test
# itself adapts at runtime to OpenCV-present / -absent builds.
add_cmocka_test(test_hdr_alignment
                SOURCES test_hdr_alignment.c
                LINK_LIBRARIES lib_darktable cmocka)

if(WIN32)
    _copy_required_library(test_hdr_alignment lib_darktable)
endif(WIN32)

# White-box tests for the internal (static) helpers of the HDR alignment code.
# Following test_filmicrgb.c, the implementation is #included directly for static
# access; lib_darktable supplies what it links against (OpenCV, glib, ...).
# C++ because hdr_alignment.cc is (OpenCV 4 has no C API).
add_cmocka_test(test_hdr_alignment_internal
                SOURCES test_hdr_alignment_internal.cc
                LINK_LIBRARIES lib_darktable cmocka)

if(WIN32)
    _copy_required_library(test_hdr_alignment_internal lib_darktable)
endif(WIN32)
