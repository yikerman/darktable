pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET GLOBAL sqlite3>=3.38)

add_library(dt_store STATIC catalog_store.cc catalog_schema/steps.cc)
target_link_libraries(dt_store PUBLIC PkgConfig::SQLITE3)

add_library(dt_versions STATIC catalog_source.cc)
target_link_libraries(dt_versions PUBLIC dt_store dt_source dt_events)

add_library(dt_facts STATIC catalog_facts.cc keywords.cc variables.cc)
set_source_files_properties(variables.cc PROPERTIES COMPILE_DEFINITIONS DT_VERSION=\"${DT_VERSION}\")
target_link_libraries(dt_facts PUBLIC dt_versions dt_camera_facts PRIVATE dt_geo PkgConfig::GLIB)

add_library(dt_photo_groups STATIC photo_groups.cc activity.cc)
target_link_libraries(dt_photo_groups PUBLIC dt_facts)

add_library(dt_regions STATIC map_regions.cc map_locations.cc)
target_link_libraries(dt_regions PUBLIC dt_facts dt_geo PRIVATE dt_queue)

add_library(dt_browse STATIC browse.cc collection_query.cc)
target_link_libraries(dt_browse PUBLIC dt_regions dt_photo_groups)

add_library(dt_revision STATIC revision.cc)
target_link_libraries(dt_revision PUBLIC dt_versions dt_refs dt_codec)

add_library(dt_style STATIC edit_style.cc edit_presets.cc style_file.cc)
target_link_libraries(dt_style PUBLIC dt_revision dt_browse dt_codec PRIVATE dt_portable)

add_library(dt_file_ops STATIC file_ops.cc local_copy.cc)
target_link_libraries(dt_file_ops PUBLIC dt_versions PRIVATE dt_queue PkgConfig::GLIB)

add_library(dt_library STATIC library.cc)
target_link_libraries(dt_library PUBLIC dt_style dt_photo_groups dt_file_ops)

add_library(dt_portable STATIC portable.cc)
target_link_libraries(dt_portable PUBLIC dt_revision dt_facts)

add_library(dt_handoff STATIC catalog_handoff.cc)
target_link_libraries(dt_handoff PUBLIC dt_store)

add_library(dt_backup STATIC backup.cc)
target_link_libraries(dt_backup PUBLIC dt_store)

add_library(dt_retention STATIC retention.cc)
target_link_libraries(dt_retention PUBLIC dt_style)

dt_fragments()
