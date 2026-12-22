# Halide emits MSVC COFF. Its /EXPORT directives disable MinGW's automatic
# plugin exports, and x64 uses a different name for the same stack probe.
function(dt_halide_mingw target)
  if(MINGW)
    if(Halide_CMAKE_TARGET STREQUAL "x86-64-windows")
      set(probe --redefine-sym=__chkstk=___chkstk_ms)
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND "${CMAKE_OBJCOPY}" --remove-section=.drectve ${probe} "$<TARGET_FILE:${target}>"
      VERBATIM)
  endif()
endfunction()

# All kernels in a pipe must use the same runtime and device context.
add_halide_runtime(dt_halide_runtime)
dt_halide_mingw(dt_halide_runtime)

add_library(dt_halide STATIC runtime.c device.c)
set_target_properties(dt_halide PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(dt_halide PRIVATE "${DARKTABLE_BINDIR}")
target_link_libraries(dt_halide PRIVATE Halide::Runtime)
if("vulkan" IN_LIST DT_GPUS)
  target_sources(dt_halide PRIVATE vulkan.c)
endif()
if("opencl" IN_LIST DT_GPUS)
  target_sources(dt_halide PRIVATE opencl.c)
  target_compile_definitions(dt_halide PRIVATE DT_HALIDE_OPENCL)
endif()

set(headers "")
set(operations "")

# Explicit capabilities keep AOT builds independent of the build machine's devices.
set(features_metal metal)
set(features_d3d12 d3d12compute)
set(features_vulkan vulkan vk_v12 vk_int16)
set(features_opencl opencl)
set(devices "")
foreach(backend IN LISTS DT_GPUS)
  list(GET features_${backend} 0 api)
  string(APPEND devices " F(${backend}, halide_${api}_device_interface)")
endforeach()

function(dt_halide_kernels source)
  get_filename_component(family "${source}" NAME_WE)
  set(generator "dt_generate_${family}")
  add_halide_generator(${generator} SOURCES ${source})
  if(TARGET ${generator})
    set_property(TARGET ${generator} PROPERTY NO_SYSTEM_FROM_IMPORTED OFF)
  endif()
  foreach(op IN LISTS ARGN)
    string(APPEND operations " F(${op}, target)")
    foreach(backend IN ITEMS cpu ${DT_GPUS})
      set(kernel "dt_hl_${op}_${backend}")
      add_halide_library(${kernel} FROM ${generator} GENERATOR dt_${op}
                         USE_RUNTIME dt_halide_runtime FEATURES ${features_${backend}})
      dt_halide_mingw(${kernel})
      target_link_libraries(dt_halide PRIVATE ${kernel})
      string(APPEND headers "#include \"${kernel}.h\"\n")
    endforeach()
  endforeach()
  set(operations "${operations}" PARENT_SCOPE)
  set(headers "${headers}" PARENT_SCOPE)
endfunction()

include(operations.cmake)

get_target_property(runtime_targets dt_halide_runtime Halide_RT_TARGETS)
if(runtime_targets MATCHES "-vulkan")
  target_compile_definitions(dt_halide PRIVATE DT_HALIDE_VULKAN)
endif()

file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dt_halide_generated.h"
     CONTENT "${headers}#define DT_HALIDE_KERNELS(F, target)${operations}\n#define DT_HALIDE_DEVICES(F)${devices}\n")
