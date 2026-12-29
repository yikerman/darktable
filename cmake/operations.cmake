# dt_operation(NAME [PANEL [QUICK] [ACTIONS]] [RESOLVE|HISTOGRAM|PREPARE|RGB_RESOLVE] [REPORT] [KERNELS kernels] [SOURCES files] [LIBRARIES libraries]
#              [PANEL_LIBRARIES libraries])
# registers src/ops/NAME from its CMakeLists.txt. settings.cc defines
# extern const operation_spec dt::ops::NAME_spec, process.cc the function
# dt::ops::NAME of the struct NAME_settings and, with RESOLVE, NAME_resolve,
# see runtime/operation.h. SOURCES
# are headless helpers. panel.cc defines
# dt::ops::NAME_panel, with QUICK also NAME_quick, with ACTIONS the shortcut
# elements in NAME_actions. The desktop compiles it.
function(dt_operation name)
  cmake_parse_arguments(OP "PANEL;QUICK;ACTIONS;RESOLVE;HISTOGRAM;PREPARE;RGB_RESOLVE;REPORT" "" "KERNELS;SOURCES;LIBRARIES;PANEL_LIBRARIES" ${ARGN})
  if(OP_UNPARSED_ARGUMENTS OR NOT name MATCHES "^[a-z][a-z0-9_]*$")
    message(FATAL_ERROR "Invalid operation declaration: ${name}")
  endif()
  get_property(names GLOBAL PROPERTY DT_OPERATIONS)
  if(name IN_LIST names)
    message(FATAL_ERROR "Duplicate operation: ${name}")
  endif()
  set_property(GLOBAL APPEND PROPERTY DT_OPERATIONS "${name}")
  if(OP_REPORT)
    set_property(GLOBAL APPEND PROPERTY DT_REPORTS "${name}")
  endif()
  if(OP_HISTOGRAM OR OP_PREPARE)
    set_property(GLOBAL APPEND PROPERTY DT_CONTEXT_RESOLVERS "${name}")
  elseif(OP_RGB_RESOLVE)
    set_property(GLOBAL APPEND PROPERTY DT_RGB_RESOLVED "${name}")
  elseif(OP_RESOLVE)
    set_property(GLOBAL APPEND PROPERTY DT_RESOLVED "${name}")
  endif()
  set(dir "${CMAKE_CURRENT_SOURCE_DIR}")
  list(TRANSFORM OP_SOURCES PREPEND "${dir}/")
  target_sources(dt_operation_settings PRIVATE "${dir}/settings.cc" ${OP_SOURCES})
  target_sources(dt_operation_code PRIVATE "${dir}/process.cc")
  dt_device_kernels(dt_operation_code ${OP_KERNELS})
  target_link_libraries(dt_operation_code PRIVATE ${OP_LIBRARIES})
  if(OP_PANEL)
    set_property(GLOBAL APPEND PROPERTY DT_CUSTOM_PANELS "${name}")
    if(OP_QUICK)
      set_property(GLOBAL APPEND PROPERTY DT_CUSTOM_QUICK "${name}")
    endif()
    if(OP_ACTIONS)
      set_property(GLOBAL APPEND PROPERTY DT_PANEL_ACTIONS "${name}")
    endif()
    dt_panel("${dir}/panel.cc" ${OP_PANEL_LIBRARIES})
  endif()
endfunction()

# a source for the desktop's panels, with the libraries it needs
function(dt_panel source)
  set_property(GLOBAL APPEND PROPERTY DT_PANEL_SOURCES "${source}")
  set_property(GLOBAL APPEND PROPERTY DT_PANEL_LIBRARIES ${ARGN})
endfunction()

# writes the lists behind dt::operations(), dt::kernel_for() and
# dt::resolver_for()
function(dt_write_operations specs_file kernels_file)
  get_property(names GLOBAL PROPERTY DT_OPERATIONS)
  get_property(resolved GLOBAL PROPERTY DT_RESOLVED)
  get_property(rgb GLOBAL PROPERTY DT_RGB_RESOLVED)
  get_property(reported GLOBAL PROPERTY DT_REPORTS)
  get_property(context_resolvers GLOBAL PROPERTY DT_CONTEXT_RESOLVERS)
  set(declarations "")
  set(specs "")
  set(kernels "")
  set(lookups "")
  set(resolvers "")
  set(reports "")
  set(includes "")
  foreach(name IN LISTS names)
    string(APPEND declarations "extern const operation_spec ${name}_spec;\n")
    string(APPEND specs "    &named(ops::${name}_spec, \"${name}\"),\n")
    string(APPEND kernels "struct ${name}_settings;\n"
      "image_buffer ${name}(device_chain &, const image_buffer &, const ${name}_settings &, const operation_context &);\n")
    string(APPEND lookups "  if(name == \"${name}\") return erased_kernel<ops::${name}>::run;\n")
  endforeach()
  foreach(name IN LISTS reported)
    string(APPEND kernels
      "typed_settings ${name}_report(device_chain &, const image_buffer &, const ${name}_settings &, const operation_context &);\n")
    string(APPEND reports "  if(name == \"${name}\") return erased_kernel<ops::${name}_report>::run;\n")
  endforeach()
  foreach(name IN LISTS resolved context_resolvers rgb)
    set(input "const image_buffer &, ")
    if(name IN_LIST context_resolvers)
      set(input "")
    elseif(name IN_LIST rgb)
      set(input "device_chain &, const image_buffer &, ")
    endif()
    string(APPEND includes "#include \"ops/${name}/settings.h\"\n")
    string(APPEND kernels
      "${name}_settings ${name}_resolve(${input}const ${name}_settings &, const operation_context &);\n")
    string(APPEND resolvers "  if(name == \"${name}\") return erased_resolver<ops::${name}_resolve>::run;\n")
  endforeach()
  file(CONFIGURE OUTPUT "${specs_file}" CONTENT
"#include \"ir/edit_binding.h\"
namespace dt::ops {
@declarations@}
namespace dt {
// kernel_for() finds an operation by the name of its directory
static const operation_spec &named(const operation_spec &spec, std::string_view directory)
{
  pre(spec.name == directory);
  return spec;
}
std::span<const operation_spec *const> operations()
{
  static const operation_spec *const entries[]{
@specs@  };
  return entries;
}
}
" @ONLY)
  file(CONFIGURE OUTPUT "${kernels_file}" CONTENT
"@includes@#include \"runtime/operation.h\"
#include <stdexcept>
namespace dt::ops {
@kernels@}
namespace dt {
operation_kernel &kernel_for(std::string_view name)
{
@lookups@  throw std::invalid_argument(\"unregistered image operation\");
}
operation_report *report_for([[maybe_unused]] std::string_view name)
{
@reports@  return nullptr;
}
operation_resolver *resolver_for([[maybe_unused]] std::string_view name)
{
@resolvers@  return nullptr;
}
}
" @ONLY)
endfunction()

# writes the list of the custom panels for ui/panels/operation_gui.cc
function(dt_write_panels file)
  get_property(panels GLOBAL PROPERTY DT_CUSTOM_PANELS)
  get_property(quick GLOBAL PROPERTY DT_CUSTOM_QUICK)
  get_property(actions GLOBAL PROPERTY DT_PANEL_ACTIONS)
  set(elements "")
  set(custom "")
  set(builders "")
  set(quick_builders "")
  foreach(name IN LISTS panels)
    string(APPEND custom "panel_content ${name}_panel(const panel_context &, instance_id);\n")
    string(APPEND builders "  if(name == \"${name}\") return ops::${name}_panel;\n")
  endforeach()
  foreach(name IN LISTS quick)
    string(APPEND custom "panel_content ${name}_quick(const panel_context &, instance_id);\n")
    string(APPEND quick_builders "  if(name == \"${name}\") return ops::${name}_quick;\n")
  endforeach()
  foreach(name IN LISTS actions)
    string(APPEND custom "std::span<const panel_element> ${name}_actions();\n")
    string(APPEND elements "  if(name == \"${name}\") return ops::${name}_actions();\n")
  endforeach()
  file(CONFIGURE OUTPUT "${file}" CONTENT
"#include \"ui/gui/actions.hpp\"
namespace dt::ops {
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
std::span<const panel_element> panel_element::list([[maybe_unused]] std::string_view name)
{
@elements@  return {};
}
}
" @ONLY)
endfunction()
