add_library(dt_picker STATIC gui/color_picker_proxy.cc)
target_link_libraries(dt_picker PUBLIC dt_switch dt_views dt_cpu)

if(NOT BUILD_DESKTOP)
  return()
endif()

# widgets and what they need from the display
add_library(dt_input STATIC gui/desktop/input.cc)
target_link_libraries(dt_input PUBLIC PkgConfig::GTK4)

add_library(dt_paint STATIC dtgtk/paint.cc)
target_link_libraries(dt_paint PUBLIC PkgConfig::GTK4)

add_library(dt_dialogs STATIC gui/desktop/dialogs.cc)
target_link_libraries(dt_dialogs PUBLIC PkgConfig::GTK4 PRIVATE dt_input)

add_library(dt_transfer STATIC gui/desktop/transfer.cc)
target_link_libraries(dt_transfer PUBLIC PkgConfig::GTK4)

add_library(dt_shell STATIC gui/workspace.cc)
target_link_libraries(dt_shell PUBLIC PkgConfig::GTK4 PRIVATE dt_input)

add_library(dt_guides STATIC gui/guides.cc)
target_link_libraries(dt_guides PUBLIC PkgConfig::GTK4)

add_library(dt_bauhaus STATIC bauhaus/controls.cc)
target_link_libraries(dt_bauhaus PUBLIC dt_input PRIVATE dt_paint)

# the picture on the screen
add_library(dt_canvas STATIC gui/presenter.cc masks/outline.cc)
target_link_libraries(dt_canvas PUBLIC dt_grid dt_cpu dt_input dt_views dt_native)

add_library(dt_thumbtable STATIC dtgtk/thumbtable.cc dtgtk/thumbnail_overlay.cc dtgtk/culling.cc)
target_link_libraries(dt_thumbtable PUBLIC dt_thumbnails dt_canvas dt_focus dt_transfer)

# editing
add_library(dt_settings STATIC gui/settings.cc)
target_link_libraries(dt_settings PUBLIC PkgConfig::GTK4)
target_link_libraries(dt_guides PUBLIC dt_settings PRIVATE dt_bauhaus dt_paint)

add_library(dt_control STATIC panels/imageop_gui.cc)
target_link_libraries(dt_control PUBLIC dt_bauhaus dt_action)

add_library(dt_quick STATIC gui/accelerators.cc libs/quick_access.cc)
target_link_libraries(dt_quick PUBLIC dt_control)

get_property(sources GLOBAL PROPERTY DT_PANEL_SOURCES)
get_property(libraries GLOBAL PROPERTY DT_PANEL_LIBRARIES)
dt_write_panels("${CMAKE_CURRENT_BINARY_DIR}/panels/operation_panels.inc")
add_library(dt_panels STATIC libs/lib.cc libs/history.cc gui/presets.cc gui/desktop/curve.cc panels/operation_gui.cc panels/tabs.cc
  panels/color_boundary.cc masks/tree.cc masks/shape_tool.cc masks/resize.cc ${sources})
target_include_directories(dt_panels PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/panels")
target_link_libraries(dt_panels PUBLIC dt_settings dt_mask_resize dt_quick dt_canvas dt_switch dt_style dt_theme dt_dialogs dt_paint dt_operations
  PRIVATE dt_guides dt_hl_colorize_pick_cpu dt_files dt_input_image dt_camera_profile ${libraries})

set(mask_presets "${PROJECT_SOURCE_DIR}/data/masks_group_presets.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${mask_presets}")
file(READ "${mask_presets}" preset_json)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/mask_presets.inc"
  CONTENT [=[R"json(@preset_json@)json"]=] @ONLY)
add_library(dt_darkroom STATIC views/darkroom.cc masks/editor.cc
  masks/layouts.cc masks/parametric_panel.cc masks/presets.cc masks/preset_menu.cc masks/host.cc)
target_include_directories(dt_darkroom PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(dt_darkroom PUBLIC dt_settings dt_transfer dt_switch dt_control dt_canvas dt_shell dt_picker dt_panels dt_dispatch dt_originals
  PRIVATE dt_input_image PkgConfig::JSON_GLIB)

# files, metadata and the other views
add_library(dt_variable_completion STATIC panels/variables.cc)
target_link_libraries(dt_variable_completion PUBLIC dt_input)

add_library(dt_files STATIC gui/import_metadata.cc gui/profile_fields.cc
  libs/export.cc libs/export_metadata.cc)
target_link_libraries(dt_files PUBLIC dt_import dt_batch dt_dialogs dt_transfer dt_theme dt_input PRIVATE dt_variable_completion dt_bauhaus dt_settings)

add_library(dt_map STATIC views/map.cc libs/geotagging.cc)
target_link_libraries(dt_map PUBLIC dt_catalog_history dt_geography dt_input dt_paint dt_transfer dt_dialogs dt_thumbtable dt_files
  PRIVATE dt_map_tiles dt_settings)

add_library(dt_slideshow STATIC views/slideshow.cc)
target_link_libraries(dt_slideshow PUBLIC dt_thumbtable)

add_library(dt_tethering STATIC views/tethering.cc libs/live_view.cc)
target_link_libraries(dt_tethering PUBLIC dt_camera dt_files dt_thumbtable dt_paint)

add_library(dt_print_view STATIC views/print.cc libs/print_settings.cc)
target_link_libraries(dt_print_view PUBLIC dt_print dt_files dt_thumbtable)

add_library(dt_share_panel STATIC libs/share_panel.cc)
target_link_libraries(dt_share_panel PUBLIC dt_share dt_files)

add_library(dt_chart_view STATIC chart/editor.cc)
target_link_libraries(dt_chart_view PUBLIC dt_chart dt_shell dt_theme dt_dialogs dt_canvas dt_bauhaus dt_paint)

# the host and the parts that register with it
add_library(dt_desk STATIC gui/view_router.cc gui/automation.cc gui/actions.cc gui/messages.cc
  libs/utility.cc libs/backgroundjobs.cc)
target_link_libraries(dt_desk PUBLIC dt_catalog_history dt_library dt_thumbtable dt_darkroom dt_files PRIVATE dt_dbus dt_scripts)
if(USE_LUA)
  target_link_libraries(dt_desk PRIVATE dt_lua_desktop)
endif()
add_library(dt_parts STATIC)
target_link_libraries(dt_parts PUBLIC dt_desk)

# The groups of the preferences, services and entries at the same position keep
# this order. A part in a fragment follows them.
dt_part(darkroom SOURCES views/editing.cc)
# further parts of editing.cc
dt_part(operations)
dt_part(colors)
dt_part(proof)
dt_part(scopes)
dt_part(modules)
dt_part(history)
dt_part(masks)
dt_part(preferences SOURCES gui/preferences.cc)
dt_part(window SOURCES gui/window_actions.cc)
set_source_files_properties(gui/window_actions.cc PROPERTIES COMPILE_DEFINITIONS DT_VERSION=\"${DT_VERSION}\")
dt_part(help)
dt_part(catalogs SOURCES gui/welcome.cc LIBRARIES dt_retention)
dt_part(welcome)
dt_part(backup SOURCES gui/backups.cc LIBRARIES dt_backup)
dt_part(metadata SOURCES gui/metadata_tags.cc libs/metadata.cc libs/metadata_view.cc libs/tagging.cc)
dt_part(map SOURCES views/mounts.cc LIBRARIES dt_map dt_slideshow)
dt_part(slideshow)
dt_part(import SOURCES libs/file_jobs.cc libs/import.cc libs/import_browser.cc libs/import_places.cc LIBRARIES dt_files dt_variable_completion)
dt_part(file_export)
dt_part(lighttable SOURCES views/lighttable.cc LIBRARIES dt_thumbtable dt_transfer)
# further parts of lighttable.cc
dt_part(collection)
dt_part(ratings SOURCES libs/ratings.cc libs/colorlabels.cc)
dt_part(culling SOURCES views/preview.cc)
dt_part(filmstrip SOURCES libs/filmstrip.cc)

dt_fragments()
