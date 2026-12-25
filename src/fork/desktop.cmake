# A part is one extern const dt::part dt::parts::NAME. REPLACES drops other
# parts by name. TEST keeps a part in that test, out of the application.
function(dt_part name)
  if(NOT BUILD_DESKTOP)
    return()
  endif()
  cmake_parse_arguments(PART "" "TEST" "REPLACES;SOURCES;LIBRARIES" ${ARGN})
  get_property(names GLOBAL PROPERTY DT_ALL_PARTS)
  if(PART_UNPARSED_ARGUMENTS OR NOT name MATCHES "^[a-z][a-z0-9_]*$" OR name IN_LIST names)
    message(FATAL_ERROR "Invalid or duplicate desktop part: ${name}")
  endif()
  set_property(GLOBAL APPEND PROPERTY DT_ALL_PARTS ${name})
  set_property(GLOBAL PROPERTY DT_PART_REPLACES_${name} ${PART_REPLACES})
  set(target "${PART_TEST}")
  if(NOT target)
    set(target dt_parts)
  endif()
  set_property(GLOBAL APPEND PROPERTY DT_PARTS_${target} ${name})
  set_property(GLOBAL APPEND PROPERTY DT_PART_SOURCES_${target} ${PART_SOURCES})
  set_property(GLOBAL APPEND PROPERTY DT_PART_LIBRARIES_${target} ${PART_LIBRARIES})
endfunction()

# an executable with desktop_parts(): those of the application and its own
function(dt_desktop target)
  set_property(GLOBAL APPEND PROPERTY DT_DESKTOPS ${target})
endfunction()

function(dt_bind_parts)
  add_library(dt_parts STATIC)
  get_property(desktops GLOBAL PROPERTY DT_DESKTOPS)
  foreach(target IN ITEMS dt_parts LISTS desktops)
    get_property(sources GLOBAL PROPERTY DT_PART_SOURCES_${target})
    get_property(libraries GLOBAL PROPERTY DT_PART_LIBRARIES_${target})
    target_sources(${target} PRIVATE ${sources})
    target_link_libraries(${target} PRIVATE ${libraries})
  endforeach()
  target_link_libraries(dt_parts PUBLIC dt_desk)

  get_property(common GLOBAL PROPERTY DT_PARTS_dt_parts)
  get_property(all GLOBAL PROPERTY DT_ALL_PARTS)
  foreach(target IN LISTS desktops)
    get_property(own GLOBAL PROPERTY DT_PARTS_${target})
    set(names ${common} ${own})
    foreach(name IN LISTS names)
      get_property(replaced GLOBAL PROPERTY DT_PART_REPLACES_${name})
      foreach(old IN LISTS replaced)
        if(NOT old IN_LIST all)
          message(FATAL_ERROR "Part ${name} replaces an unknown part: ${old}")
        endif()
        list(REMOVE_ITEM names ${old})
      endforeach()
    endforeach()
    set(declarations "")
    set(entries "")
    foreach(name IN LISTS names)
      string(APPEND declarations "extern const part ${name};\n")
      string(APPEND entries "  &parts::${name},\n")
    endforeach()
    set(file "${CMAKE_CURRENT_BINARY_DIR}/desktop_parts_${target}.cc")
    file(CONFIGURE OUTPUT "${file}" CONTENT
"#include \"gui/view_router.hpp\"
namespace dt::parts {
@declarations@}
namespace dt {
std::span<const part *const> desktop_parts()
{
  static const part *const entries[]{
@entries@  };
  return entries;
}
}
" @ONLY)
    target_sources(${target} PRIVATE "${file}")
    target_link_libraries(${target} PRIVATE dt_parts)
  endforeach()
endfunction()
