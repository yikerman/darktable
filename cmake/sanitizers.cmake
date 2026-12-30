# DT_SANITIZE=address finds memory errors, leaks and undefined behavior
# DT_SANITIZE=thread finds data races, including in the generated Halide runtime and kernels
# neither mode instruments system libraries
set(DT_SANITIZE "" CACHE STRING "Instrument the build: address or thread")
set_property(CACHE DT_SANITIZE PROPERTY STRINGS "" address thread)

function(_dt_instrument directory)
  dt_compiled_targets(targets "${directory}")
  # generators run during the build and link only Halide
  list(FILTER targets EXCLUDE REGEX "^dt_generate_")
  foreach(target IN LISTS targets)
    # code from src/external shares containers with ours, so ASan needs both.
    # its undefined behavior is not ours to fix
    set(kinds ${DT_SANITIZE})
    if(DT_SANITIZE STREQUAL "address" AND NOT directory MATCHES "/external/")
      list(APPEND kinds undefined float-cast-overflow)
    endif()
    list(JOIN kinds "," kinds)
    # the fuzz targets in tests/fuzz see which code an input reaches
    if(DT_SANITIZE STREQUAL "address" AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
      target_compile_options(${target} PRIVATE -fsanitize=fuzzer-no-link)
    endif()
    target_compile_options(${target} PRIVATE -fsanitize=${kinds} -fno-sanitize-recover=all
                           -fno-omit-frame-pointer -D_GLIBCXX_ASSERTIONS)
    target_link_options(${target} PRIVATE -fsanitize=${kinds})
  endforeach()
  get_property(children DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
  foreach(child IN LISTS children)
    _dt_instrument("${child}")
  endforeach()
endfunction()

function(_dt_adapt_tests directory environment)
  get_property(tests DIRECTORY "${directory}" PROPERTY TESTS)
  foreach(test IN LISTS tests)
    set_property(TEST ${test} DIRECTORY "${directory}" APPEND PROPERTY ENVIRONMENT ${environment})
    get_property(seconds TEST ${test} DIRECTORY "${directory}" PROPERTY TIMEOUT)
    if(seconds)
      math(EXPR seconds "${seconds} * 10")
      set_property(TEST ${test} DIRECTORY "${directory}" PROPERTY TIMEOUT ${seconds})
    endif()
  endforeach()
  get_property(children DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
  foreach(child IN LISTS children)
    _dt_adapt_tests("${child}" "${environment}")
  endforeach()
endfunction()

# call last, when all targets and tests exist
function(dt_sanitize)
  if(NOT DT_SANITIZE)
    return()
  endif()
  if(NOT DT_SANITIZE MATCHES "^(address|thread)$")
    message(FATAL_ERROR "DT_SANITIZE is address or thread")
  endif()
  _dt_instrument("${CMAKE_CURRENT_SOURCE_DIR}")

  set(lists "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/sanitizers")
  if(DT_SANITIZE STREQUAL "address")
    set(environment "ASAN_OPTIONS=check_initialization_order=1"
        "LSAN_OPTIONS=suppressions=${lists}/leaks.supp:print_suppressions=0" "UBSAN_OPTIONS=print_stacktrace=1")
  else()
    set(environment "TSAN_OPTIONS=suppressions=${lists}/threads.supp:print_suppressions=0:second_deadlock_stack=1")
  endif()
  # Mesa starts C11 threads, which the runtimes do not see. they report what such a thread holds
  list(APPEND environment GDK_DISABLE=gl,vulkan)
  _dt_adapt_tests("${CMAKE_CURRENT_SOURCE_DIR}" "${environment}")
endfunction()
