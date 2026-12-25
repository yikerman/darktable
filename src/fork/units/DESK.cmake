if(BUILD_DESKTOP)
  add_library(dt_desk STATIC ${DT_SRC}/gui/view_router.cc ${DT_SRC}/gui/actions.cc ${DT_SRC}/gui/messages.cc
    ${DT_SRC}/gui/settings.cc ${DT_SRC}/libs/utility.cc ${DT_SRC}/libs/backgroundjobs.cc)
  target_link_libraries(dt_desk PUBLIC dt_library dt_thumbtable dt_darkroom dt_files)
  execute_process(COMMAND git describe --tags --always --dirty WORKING_DIRECTORY ${DT_SRC}
    OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  target_compile_definitions(dt_desk PUBLIC DT_VERSION="${version}")

  dt_part(preferences SOURCES ${DT_SRC}/gui/preferences.cc)
  dt_part(window SOURCES ${DT_SRC}/gui/window_actions.cc)
  dt_part(help)
  dt_part(catalogs SOURCES ${DT_SRC}/gui/welcome.cc LIBRARIES dt_retention)
  dt_part(welcome)
  dt_part(backup SOURCES ${DT_SRC}/gui/backups.cc LIBRARIES dt_backup)
  dt_part(metadata SOURCES ${DT_SRC}/libs/metadata.cc LIBRARIES dt_metadata)
  dt_part(map SOURCES ${DT_SRC}/views/mounts.cc LIBRARIES dt_map dt_slideshow)
  dt_part(slideshow)

  dt_gtk_test(DESK_CANVAS ${DT_TESTS}/DESK/canvas.cc dt_darkroom TIFF::TIFF)
  dt_gtk_test(DESK ${DT_TESTS}/DESK/desk.cc dt_backup TIFF::TIFF)
  dt_gtk_test(DESK_SAVE ${DT_TESTS}/DESK/save.cc TIFF::TIFF)
  if(BUILD_TESTING)
    dt_part(probe_part REPLACES culling SOURCES ${DT_TESTS}/DESK/probe.cc TEST test_DESK)
    dt_desktop(test_DESK)
    dt_desktop(test_DESK_SAVE)
    # it waits for the bound of automatic saving many times
    set_tests_properties(DESK_SAVE PROPERTIES TIMEOUT 90)
  endif()
endif()
