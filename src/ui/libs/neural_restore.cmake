dt_part(ai_preferences SOURCES gui/preferences_ai.cc LIBRARIES dt_derived)
dt_part(neural_restore SOURCES libs/neural_restore.cc LIBRARIES dt_derived)

target_sources(dt_darkroom PRIVATE masks/object_tool.cc)
target_link_libraries(dt_darkroom PRIVATE dt_restore dt_object_refine)
