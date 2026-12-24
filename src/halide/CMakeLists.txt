cmake_minimum_required(VERSION 3.28)
project(darktable-kernels LANGUAGES CXX)

find_package(Halide 23 CONFIG REQUIRED)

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

add_library(dt_halide INTERFACE)
target_link_libraries(dt_halide INTERFACE Halide::Runtime)

function(dt_halide_kernels source)
  # Explicit capabilities keep AOT builds independent of the build machine's devices.
  set(features_metal metal)
  set(features_d3d12 d3d12compute)
  set(features_vulkan vulkan vk_v12 vk_int16)
  set(features_opencl opencl)

  get_filename_component(family "${source}" NAME_WE)
  set(generator "dt_generate_${family}")
  if(NOT TARGET ${generator})
    add_halide_generator(${generator} SOURCES "${source}")
    if(TARGET ${generator})
      target_include_directories(${generator} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
    endif()
  endif()
  foreach(op IN LISTS ARGN)
    foreach(backend IN ITEMS cpu ${DT_GPUS})
      set(kernel "dt_hl_${op}_${backend}")
      add_halide_library(${kernel} FROM ${generator} GENERATOR dt_${op}
                         USE_RUNTIME dt_halide_runtime FEATURES ${features_${backend}} ${dt_features_${backend}_${op}})
      dt_halide_mingw(${kernel})
      target_link_libraries(dt_halide INTERFACE ${kernel})
    endforeach()
  endforeach()
endfunction()

include(operations.cmake)
