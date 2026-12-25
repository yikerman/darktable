# Compiler flags of darktable's own C++. Code in src/external keeps its own.

# every target that compiles something in one directory
function(dt_compiled_targets result directory)
  set(found "")
  get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
  foreach(target IN LISTS targets)
    get_target_property(type ${target} TYPE)
    if(type MATCHES "^(EXECUTABLE|(STATIC|SHARED|MODULE|OBJECT)_LIBRARY)$")
      list(APPEND found ${target})
    endif()
  endforeach()
  set(${result} ${found} PARENT_SCOPE)
endfunction()

set(dt_strict_flags -fno-rtti -Wall -Wextra -Wnon-virtual-dtor -Woverloaded-virtual -Wformat=2
    -Wimplicit-fallthrough -Werror=switch -Werror=return-type -Werror=uninitialized)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  # Clang has only the full -Wshadow, which rejects a local named like a member
  list(APPEND dt_strict_flags -Wshadow=compatible-local)
endif()

# OpenEXR finds the type of an attribute with dynamic_cast, in inline functions
# and in its library. Both need the type information of what a unit creates.
function(dt_uses_rtti)
  set_property(SOURCE ${ARGN} APPEND PROPERTY COMPILE_OPTIONS -frtti)
endfunction()

function(dt_strict directory)
  dt_compiled_targets(targets "${directory}")
  foreach(target IN LISTS targets)
    # Halide shows the warnings of its own headers unless told otherwise
    set_target_properties(${target} PROPERTIES NO_SYSTEM_FROM_IMPORTED OFF)
    target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${dt_strict_flags}>")
  endforeach()
endfunction()
