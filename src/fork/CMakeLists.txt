cmake_minimum_required(VERSION 3.28)
project(darktable LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
include(CTest)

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

# Fragments declare targets and link their dependencies by name. They must
# not rely on another fragment having been evaluated first.
file(GLOB units CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/units/*.cmake")
foreach(unit IN LISTS units)
  include("${unit}")
endforeach()
