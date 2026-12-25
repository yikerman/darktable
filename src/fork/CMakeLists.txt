cmake_minimum_required(VERSION 3.28)
project(darktable LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
include(CTest)
include(../../cmake/strict.cmake)
include(../../cmake/sanitizers.cmake)

get_filename_component(DT_SRC "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(DT_TESTS "${DT_SRC}/tests/unittests/fork")
include_directories("${DT_SRC}")

# Only linked operations need AOT code in the application build.
find_package(Halide 23 CONFIG REQUIRED)
add_subdirectory(../halide halide EXCLUDE_FROM_ALL)

function(dt_test name source)
  if(BUILD_TESTING)
    add_executable(test_${name} "${source}")
    target_link_libraries(test_${name} PRIVATE ${ARGN})
    add_test(NAME ${name} COMMAND test_${name})
  endif()
endfunction()

option(BUILD_DESKTOP "Build the darktable desktop" ON)
if(BUILD_DESKTOP)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4>=4.16)

  function(dt_gtk_run name)
    add_test(NAME ${name} COMMAND sh "${DT_TESTS}/GTK_BUILD/run.sh" ${ARGN})
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
  endfunction()

  function(dt_gtk_test name source)
    if(BUILD_TESTING)
      add_executable(test_${name} "${source}")
      target_link_libraries(test_${name} PRIVATE PkgConfig::GTK4 ${ARGN})
      dt_gtk_run(${name} $<TARGET_FILE:test_${name}>)
    endif()
  endfunction()
endif()

include(device.cmake)
include(operations.cmake)
include(desktop.cmake)

# Fragments declare targets and link their dependencies by name. They must
# not rely on another fragment having been evaluated first.
file(GLOB units CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/units/*.cmake")
foreach(unit IN LISTS units)
  include("${unit}")
endforeach()
dt_bind_operations()
if(BUILD_DESKTOP)
  dt_bind_parts()
endif()

dt_strict(.)
dt_strict(../halide)
dt_sanitize()
