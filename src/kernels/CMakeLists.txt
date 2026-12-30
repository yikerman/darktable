if(DT_SANITIZE STREQUAL "thread")
  # all targets of the shared runtime must agree on tsan, so use only the targets supplied by the kernels
  set(runtime_options NO_DEFAULT_TARGETS)
  set(common_features tsan)
endif()
add_halide_runtime(dt_halide_runtime ${runtime_options})

# Explicit capabilities keep AOT builds independent of the build machine's devices.
set(features_vulkan vulkan vk_v12 vk_int16)
set(features_opencl opencl)

# Each source is a generator program, and each name dt_NAME that it registers
# becomes a kernel dt_hl_NAME_cpu, with one more for each entry of DT_GPUS.
# SOURCE.cmake may set dt_features_BACKEND_NAME for a kernel that needs an
# optional capability of the device.
file(GLOB sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${sources})
dt_fragments()

set(kernels "")
foreach(source IN LISTS sources)
  get_filename_component(family "${source}" NAME_WE)
  file(READ "${source}" text)
  string(REGEX MATCHALL "\nHALIDE_REGISTER_GENERATOR *\\([^;()]*\\)" registered "${text}")
  if(NOT registered)
    message(FATAL_ERROR "${source} registers no generator")
  endif()
  set(generator dt_generate_${family})
  add_halide_generator(${generator} SOURCES "${source}")
  foreach(line IN LISTS registered)
    if(NOT line MATCHES ",[ \n]*dt_([a-z0-9_]+)\\)$")
      message(FATAL_ERROR "${source}: cannot read ${line}")
    endif()
    set(op ${CMAKE_MATCH_1})
    foreach(backend IN ITEMS cpu ${DT_GPUS})
      set(kernel "dt_hl_${op}_${backend}")
      add_halide_library(${kernel} FROM ${generator} GENERATOR dt_${op}
                         USE_RUNTIME dt_halide_runtime
                         FEATURES ${common_features} ${features_${backend}} ${dt_features_${backend}_${op}})
      list(APPEND kernels ${kernel})
    endforeach()
  endforeach()
endforeach()

# a build makes only the kernels that something links. this makes all of them
add_custom_target(dt_kernels DEPENDS ${kernels})
