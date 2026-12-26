# what an operation says about itself is extern const dt::laws::statement dt::laws::NAME_laws in
# tests/unit/OP_NAME/laws.cc
file(GLOB statements CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/tests/unit/OP_*/laws.cc")
set(declarations "")
set(lookups "")
foreach(source IN LISTS statements)
  string(REGEX REPLACE ".*/OP_(.*)/laws.cc" "\\1" name "${source}")
  string(APPEND declarations "extern const statement ${name}_laws;\n")
  string(APPEND lookups "  if(name == \"${name}\") return &${name}_laws;\n")
endforeach()
file(CONFIGURE OUTPUT statements.cc CONTENT
"#include \"tests/laws/op_laws.hpp\"
namespace dt::laws {
@declarations@const statement *statement_for([[maybe_unused]] std::string_view name)
{
@lookups@  return nullptr;
}
}
" @ONLY)

add_library(dt_laws STATIC generate.cc pictures.cc op_laws.cc edits.cc)
target_link_libraries(dt_laws PUBLIC dt_cpu)
add_library(dt_statements STATIC ${statements} "${CMAKE_CURRENT_BINARY_DIR}/statements.cc")
target_link_libraries(dt_statements PUBLIC dt_fields)

dt_test(LAWS_EVALUATE evaluate.cc dt_laws dt_statements dt_dispatch dt_operations)
dt_device_tests(LAWS_EVALUATE)

# defines its own operations in place of the generated lists
dt_test(LAWS_BROKEN broken.cc dt_laws)
dt_device_kernels(test_LAWS_BROKEN copy_window)
dt_test(LAWS_MASKS masks.cc dt_laws dt_operation_specs)
dt_test(LAWS_VALUES values.cc dt_laws dt_codec dt_session dt_operations)

dt_test(LAWS_CONTRACTS contracts.cc dt_codec dt_session dt_dispatch dt_operation_specs)
# the message that each case of rejected.cc has to fail with
function(dt_rejected case message)
  add_test(NAME LAWS_REJECTED_${case} COMMAND "${CMAKE_CXX_COMPILER}" -std=c++${CMAKE_CXX_STANDARD} -fsyntax-only
    ${dt_strict_flags} -DCASE=${case} -I "${DT_SRC}" -isystem
    "$<JOIN:$<TARGET_PROPERTY:Halide::Runtime,INTERFACE_INCLUDE_DIRECTORIES>,;-isystem;>"
    "${CMAKE_CURRENT_SOURCE_DIR}/rejected.cc" COMMAND_EXPAND_LISTS)
  if(message)
    set_tests_properties(LAWS_REJECTED_${case} PROPERTIES PASS_REGULAR_EXPRESSION "${message}")
  endif()
endfunction()
dt_rejected(0 "")
dt_rejected(1 "rejected.cc:[0-9:]+ error: enumeration value .*rgb.* not handled in switch")
dt_rejected(2 "device.h:[0-9:]+ error: static assertion failed")
dt_rejected(3 "buffer.h:[0-9:]+ error: static assertion failed")

# LAWS_NAME for every registered operation
add_executable(test_LAWS_OPS ops.cc)
target_link_libraries(test_LAWS_OPS PRIVATE dt_laws dt_statements dt_operations)
get_property(names GLOBAL PROPERTY DT_OPERATIONS)
foreach(name IN LISTS names)
  # 14 methods in one operation
  set(more "")
  if(name STREQUAL "demosaic")
    set(more --cases 300)
  endif()
  add_test(NAME LAWS_${name} COMMAND test_LAWS_OPS ${name} ${more})
  foreach(backend IN LISTS DT_GPUS)
    add_test(NAME LAWS_${name}_${backend} COMMAND test_LAWS_OPS ${name} ${backend} ${more})
    set_tests_properties(LAWS_${name}_${backend} PROPERTIES RESOURCE_LOCK gpu)
  endforeach()
endforeach()
