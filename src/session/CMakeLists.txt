add_library(dt_session STATIC edit_session.cc)
target_link_libraries(dt_session PUBLIC dt_order)

add_library(dt_document STATIC session_store.cc)
target_link_libraries(dt_document PUBLIC dt_revision dt_session PRIVATE dt_photo_groups)

add_library(dt_action STATIC edit_action.cc)
target_link_libraries(dt_action PUBLIC dt_order dt_operation_settings dt_session dt_events)

add_library(dt_switch STATIC edit_switch.cc)
target_link_libraries(dt_switch PUBLIC dt_document dt_action dt_queue PRIVATE dt_cpu dt_photo_groups dt_spektra)

add_library(dt_views STATIC render_view.cc)
target_link_libraries(dt_views PUBLIC dt_request dt_queue dt_events)

add_library(dt_originals STATIC decoded_originals.cc)
target_link_libraries(dt_originals PUBLIC dt_request dt_queue PRIVATE dt_cpu)

add_library(dt_pin STATIC jobs/pinned_export.cc)
target_link_libraries(dt_pin PUBLIC dt_queue dt_request dt_session)

add_library(dt_file STATIC edited_export.cc jobs/sidecar.cc)
target_link_libraries(dt_file PUBLIC dt_pin dt_cpu dt_dispatch dt_encoders dt_input_image dt_operations
  PRIVATE PkgConfig::GLIB)

add_library(dt_batch STATIC jobs/export_batch.cc jobs/export_preset.cc)
target_link_libraries(dt_batch PUBLIC dt_file dt_library dt_handoff PRIVATE dt_values PkgConfig::GLIB)

add_library(dt_import STATIC prepare_import.cc jobs/film_jobs.cc)
target_link_libraries(dt_import PUBLIC dt_library dt_queue PRIVATE dt_cpu dt_input_image dt_operations PkgConfig::GLIB)

add_library(dt_thumbnails STATIC thumbnail.cc)
target_link_libraries(dt_thumbnails PUBLIC dt_focus dt_cpu dt_browse dt_dispatch dt_revision dt_queue dt_operations
  PRIVATE dt_input_image)

find_package(LibXml2 2.6 REQUIRED)
add_library(dt_geography STATIC geotagging.cc location.cc map_settings.cc)
target_link_libraries(dt_geography PUBLIC dt_browse PRIVATE LibXml2::LibXml2 PkgConfig::GLIB)

add_library(dt_map_tiles STATIC map_tiles.cc)
target_link_libraries(dt_map_tiles PUBLIC dt_geography PRIVATE dt_queue CURL::libcurl PkgConfig::GLIB)

dt_fragments()
