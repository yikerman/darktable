# the fields, defaults and rules of the registered operations, and their code
add_library(dt_operation_settings STATIC)
target_link_libraries(dt_operation_settings PUBLIC dt_fields dt_grid)
add_library(dt_operation_code STATIC)
target_link_libraries(dt_operation_code PUBLIC dt_operation_settings dt_operation_runner)

file(GLOB operations CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/*/CMakeLists.txt")
foreach(operation IN LISTS operations)
  get_filename_component(operation "${operation}" DIRECTORY)
  add_subdirectory(${operation})
endforeach()

# The lower layers call operations() and kernel_for() without knowing who
# defines them. As objects, the two lists reach a program wherever it links
# them. A test of its own operations leaves out dt_operation_specs and
# dt_operations and defines both functions.
dt_write_operations("${CMAKE_CURRENT_BINARY_DIR}/operation_specs.cc" "${CMAKE_CURRENT_BINARY_DIR}/operation_kernels.cc")
add_library(dt_operation_spec_list OBJECT "${CMAKE_CURRENT_BINARY_DIR}/operation_specs.cc")
target_link_libraries(dt_operation_spec_list PUBLIC dt_fields)
add_library(dt_operation_specs INTERFACE)
target_link_libraries(dt_operation_specs INTERFACE dt_operation_settings $<TARGET_OBJECTS:dt_operation_spec_list>)

add_library(dt_operation_kernel_list OBJECT "${CMAKE_CURRENT_BINARY_DIR}/operation_kernels.cc")
target_link_libraries(dt_operation_kernel_list PUBLIC dt_operation_runner)
add_library(dt_operations INTERFACE)
target_link_libraries(dt_operations INTERFACE dt_operation_code dt_operation_specs
  $<TARGET_OBJECTS:dt_operation_kernel_list>)
