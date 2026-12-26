# libFuzzer comes with Clang, and finds more with the sanitizers
if(NOT DT_SANITIZE STREQUAL "address" OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  return()
endif()

set(corpus "${PROJECT_BINARY_DIR}/fuzz")
add_executable(fuzz_seeds seeds.cc)
target_link_libraries(fuzz_seeds PRIVATE dt_laws dt_portable dt_material dt_operations TIFF::TIFF)
target_compile_definitions(fuzz_seeds PRIVATE DT_SAVED_EDITS="${PROJECT_SOURCE_DIR}/tests/unit/UPGRADE/encoding-4")
add_test(NAME FUZZ_SEEDS COMMAND fuzz_seeds "${corpus}/seeds")
set_tests_properties(FUZZ_SEEDS PROPERTIES FIXTURES_SETUP fuzz_seeds)

# dt_fuzz(NAME RUNS libraries): the program fuzz_NAME from NAME.cc, and a short test of it that is always the same. for
# longer, in the build directory:
#   mkdir -p fuzz/NAME && bin/fuzz_NAME -max_total_time=3600 fuzz/NAME fuzz/seeds/NAME
function(dt_fuzz name runs)
  add_executable(fuzz_${name} ${name}.cc)
  target_link_libraries(fuzz_${name} PRIVATE ${ARGN})
  target_link_options(fuzz_${name} PRIVATE -fsanitize=fuzzer)
  string(TOUPPER "FUZZ_${name}" test)
  # an empty first directory, so that the seeds stay as they are
  add_test(NAME ${test} COMMAND sh -c "rm -rf \"$1\" && mkdir -p \"$1\" && exec \"$2\" -runs=${runs} -seed=1 -timeout=20 \
-rss_limit_mb=4096 -print_final_stats=1 \"$1\" \"$3\"" sh "${corpus}/${name}.test" $<TARGET_FILE:fuzz_${name}> "${corpus}/seeds/${name}")
  set_tests_properties(${test} PROPERTIES FIXTURES_REQUIRED fuzz_seeds)
endfunction()

dt_fuzz(edit 50000 dt_codec dt_operation_specs)
dt_fuzz(order 2000 dt_laws dt_codec dt_operations)
dt_fuzz(portable 500 dt_portable dt_operation_specs)
dt_fuzz(picture 50000 dt_cpu dt_camera_profile dt_input_image dt_material dt_operations)
dt_fuzz(text 50000 dt_chart dt_commands dt_geography dt_camera_facts)
