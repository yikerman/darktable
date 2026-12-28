# dt_test(ID SOURCE libraries): the program test_ID, run as the test ID
function(dt_test name source)
  add_executable(test_${name} "${source}")
  target_link_libraries(test_${name} PRIVATE ${ARGN})
  add_test(NAME ${name} COMMAND test_${name})
endfunction()

# dt_device_tests(ID arguments): test_ID again on each device, with its name first
function(dt_device_tests name)
  foreach(backend IN LISTS DT_GPUS)
    add_test(NAME ${name}_${backend} COMMAND test_${name} ${backend} ${ARGN})
    set_tests_properties(${name}_${backend} PROPERTIES RESOURCE_LOCK gpu)
  endforeach()
endfunction()

# dt_gtk_run(ID command): on an X display of its own. nothing without a desktop
function(dt_gtk_run name)
  if(BUILD_DESKTOP)
    add_test(NAME ${name} COMMAND sh "${PROJECT_SOURCE_DIR}/tests/unit/GTK_BUILD/run.sh" ${ARGN})
    set_tests_properties(${name} PROPERTIES TIMEOUT 30)
    # keep the same logical desktop when replaying pointer gestures at 2x
    if("GDK_SCALE=2" IN_LIST ARGN)
      set_property(TEST ${name} APPEND PROPERTY ENVIRONMENT "DT_TEST_SCREEN=2560x1920")
    endif()
  endif()
endfunction()

function(dt_gtk_test name source)
  if(BUILD_DESKTOP)
    add_executable(test_${name} "${source}")
    target_link_libraries(test_${name} PRIVATE PkgConfig::GTK4 ${ARGN})
    dt_gtk_run(${name} $<TARGET_FILE:test_${name}>)
  endif()
endfunction()
