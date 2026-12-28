dt_part(inspection_controls SOURCES views/inspection.cc)
dt_part(navigation SOURCES libs/navigation.cc)
target_link_libraries(dt_darkroom PRIVATE dt_focus dt_hl_picker_labels_cpu)
target_sources(dt_darkroom PRIVATE libs/colorpicker.cc)
