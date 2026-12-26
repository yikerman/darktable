include(${PROJECT_SOURCE_DIR}/cmake/tests.cmake)

# for tests/unit/support and the fixtures of other tests
include_directories("${PROJECT_SOURCE_DIR}")
set(DT_RAW_FIXTURES "${DT_SRC}/tests/integration/images" CACHE PATH "Directory of RAW integration originals")

file(GLOB directories CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/*/CMakeLists.txt" "${CMAKE_CURRENT_SOURCE_DIR}/*/*/CMakeLists.txt")
foreach(directory IN LISTS directories)
  get_filename_component(directory "${directory}" DIRECTORY)
  add_subdirectory(${directory})
endforeach()
