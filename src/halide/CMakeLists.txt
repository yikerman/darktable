add_halide_generator(dt_generators SOURCES exposure.cc sigmoid.cc)
set_property(TARGET dt_generators PROPERTY NO_SYSTEM_FROM_IMPORTED OFF)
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
foreach(op IN ITEMS exposure sigmoid_channels sigmoid_ratio)
  string(APPEND operations " F(${op}, target)")
  foreach(backend IN ITEMS cpu opencl cuda vulkan)
    set(kernel "dt_hl_${op}_${backend}")
    add_halide_library(${kernel} FROM dt_generators GENERATOR dt_${op}
                       USE_RUNTIME dt_halide_runtime FEATURES ${features_${backend}})
    target_link_libraries(dt_halide PRIVATE ${kernel})
    string(APPEND headers "#include \"${kernel}.h\"\n")
  endforeach()
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dt_halide_generated.h"
     CONTENT "${headers}#define DT_HALIDE_KERNELS(F, target)${operations}\n")
