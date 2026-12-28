add_library(dt_variables STATIC variables.cc)
set_source_files_properties(variables.cc PROPERTIES COMPILE_DEFINITIONS DT_VERSION=\"${DT_VERSION}\")
target_link_libraries(dt_variables PRIVATE dt_geo dt_camera_facts PkgConfig::GLIB)
