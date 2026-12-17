# All kernels in a pipe must use the same runtime and device context.
add_halide_runtime(dt_halide_runtime)

add_library(dt_halide STATIC runtime.c)
set_target_properties(dt_halide PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(dt_halide PRIVATE "${DARKTABLE_BINDIR}")
target_link_libraries(dt_halide PRIVATE Halide::Runtime)

set(headers "")
set(operations "")

# Explicit capabilities keep AOT builds independent of the build machine's devices.
set(features_opencl opencl)
set(features_cuda cuda cuda_capability_75)
set(features_vulkan vulkan vk_v12)
function(dt_halide_kernels source)
  get_filename_component(family "${source}" NAME_WE)
  set(generator "dt_generate_${family}")
  add_halide_generator(${generator} SOURCES ${source})
  set_property(TARGET ${generator} PROPERTY NO_SYSTEM_FROM_IMPORTED OFF)
  foreach(op IN LISTS ARGN)
    string(APPEND operations " F(${op}, target)")
    foreach(backend IN ITEMS cpu opencl cuda vulkan)
      set(kernel "dt_hl_${op}_${backend}")
      add_halide_library(${kernel} FROM ${generator} GENERATOR dt_${op}
                         USE_RUNTIME dt_halide_runtime FEATURES ${features_${backend}})
      target_link_libraries(dt_halide PRIVATE ${kernel})
      string(APPEND headers "#include \"${kernel}.h\"\n")
    endforeach()
  endforeach()
  set(operations "${operations}" PARENT_SCOPE)
  set(headers "${headers}" PARENT_SCOPE)
endfunction()

dt_halide_kernels(exposure.cc exposure)
dt_halide_kernels(colorin.cc colorin)
dt_halide_kernels(colorspaces.cc rgb_to_lab lab_to_rgb)
dt_halide_kernels(channelmixerrgb.cc channelmixerrgb)
dt_halide_kernels(sigmoid.cc sigmoid_channels sigmoid_ratio)
dt_halide_kernels(colorcontrast.cc colorcontrast)
dt_halide_kernels(primaries.cc primaries)
dt_halide_kernels(colorcorrection.cc colorcorrection)
dt_halide_kernels(negadoctor.cc negadoctor)
dt_halide_kernels(colorize.cc colorize)
dt_halide_kernels(vibrance.cc vibrance)
dt_halide_kernels(velvia.cc velvia)

file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dt_halide_generated.h"
     CONTENT "${headers}#define DT_HALIDE_KERNELS(F, target)${operations}\n")
