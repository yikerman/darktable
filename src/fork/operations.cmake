add_library(dt_fields STATIC ${DT_SRC}/develop/edit_binding.cc)
target_link_libraries(dt_fields PUBLIC dt_shape)
target_include_directories(dt_fields PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
add_library(dt_operations STATIC ${DT_SRC}/develop/render/operation.cc)
target_link_libraries(dt_operations PUBLIC dt_fields dt_device dt_target dt_input_image)

function(dt_operation name)
  cmake_parse_arguments(OP "PANEL;QUICK" "" "KERNELS;LIBRARIES" ${ARGN})
  if(OP_UNPARSED_ARGUMENTS OR NOT name MATCHES "^[a-z][a-z0-9_]*$")
    message(FATAL_ERROR "Invalid operation declaration: ${name}")
  endif()
  get_property(names TARGET dt_fields PROPERTY DT_OPERATIONS)
  if(name IN_LIST names)
    message(FATAL_ERROR "Duplicate operation: ${name}")
  endif()
  set_property(TARGET dt_fields APPEND PROPERTY DT_OPERATIONS "${name}")
  set(dir "${DT_SRC}/develop/operations/${name}")
  target_sources(dt_fields PRIVATE "${dir}/settings.cc")
  target_sources(dt_operations PRIVATE "${dir}/process.cc")
  dt_device_kernels(dt_operations ${OP_KERNELS})
  target_link_libraries(dt_operations PRIVATE ${OP_LIBRARIES})
  if(BUILD_DESKTOP AND OP_PANEL)
    target_sources(dt_panels PRIVATE "${dir}/panel.cc")
    set_property(TARGET dt_fields APPEND PROPERTY DT_CUSTOM_PANELS "${name}")
    if(OP_QUICK)
      set_property(TARGET dt_fields APPEND PROPERTY DT_CUSTOM_QUICK "${name}")
    endif()
  endif()
endfunction()

function(dt_bind_operations)
  get_property(names TARGET dt_fields PROPERTY DT_OPERATIONS)
  get_property(panels TARGET dt_fields PROPERTY DT_CUSTOM_PANELS)
  get_property(quick TARGET dt_fields PROPERTY DT_CUSTOM_QUICK)
  set(declarations "")
  set(specs "")
  set(kernels "")
  set(lookups "")
  set(custom "")
  set(builders "")
  set(quick_builders "")
  foreach(name IN LISTS names)
    string(APPEND declarations "extern const operation_spec ${name}_spec;\n")
    string(APPEND specs "  &ops::${name}_spec,\n")
    string(APPEND kernels "extern operation_kernel ${name};\n")
    string(APPEND lookups "  if(name == \"${name}\") return ops::${name};\n")
    if(name IN_LIST panels)
      string(APPEND custom "panel_content ${name}_panel(const panel_context &, instance_id);\n")
      string(APPEND builders "  if(name == \"${name}\") return ops::${name}_panel;\n")
    endif()
    if(name IN_LIST quick)
      string(APPEND custom "panel_content ${name}_quick(const panel_context &, instance_id);\n")
      string(APPEND quick_builders "  if(name == \"${name}\") return ops::${name}_quick;\n")
    endif()
  endforeach()
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/operation_fields.inc" CONTENT
"namespace dt::ops {
@declarations@}
namespace dt {
std::span<const operation_spec *const> operations()
{
  static const operation_spec *const entries[]{
@specs@  };
  return entries;
}
}
" @ONLY)
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/operation_kernels.inc" CONTENT
"namespace dt::ops {
@kernels@}
namespace dt {
operation_kernel &kernel_for(std::string_view name)
{
@lookups@  throw std::invalid_argument(\"unregistered image operation\");
}
}
" @ONLY)
  if(BUILD_DESKTOP)
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/operation_panels.inc" CONTENT
"namespace dt::ops {
@custom@}
namespace dt {
static auto _builder([[maybe_unused]] std::string_view name) -> decltype(panel_definition::build)
{
@builders@  return nullptr;
}
static auto _quick_builder([[maybe_unused]] std::string_view name) -> decltype(panel_definition::quick)
{
@quick_builders@  return nullptr;
}
}
" @ONLY)
  endif()
endfunction()
