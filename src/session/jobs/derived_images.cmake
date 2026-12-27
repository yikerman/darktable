add_library(dt_derived STATIC jobs/derived_images.cc)
target_link_libraries(dt_derived PUBLIC dt_import dt_hdr_merge dt_restore dt_document
  PRIVATE dt_hl_pack_u16_cpu dt_dispatch dt_frame dt_encoders dt_dng dt_codec dt_operations PkgConfig::GLIB)
