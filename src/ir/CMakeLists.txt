add_library(dt_events STATIC edit_events.cc)
target_link_libraries(dt_events PUBLIC dt_order)

add_library(dt_shape STATIC masks/shape.cc masks/path.cc masks/brush.cc)

add_library(dt_fields STATIC edit_binding.cc)
target_link_libraries(dt_fields PUBLIC dt_shape)

add_library(dt_order STATIC edit_order.cc)
target_link_libraries(dt_order PUBLIC dt_fields PRIVATE Halide::Runtime)

add_library(dt_codec STATIC edit_codec.cc)
target_link_libraries(dt_codec PUBLIC dt_order)

add_library(dt_refs STATIC revision_refs.cc)
target_link_libraries(dt_refs PUBLIC dt_order dt_source)

add_library(dt_request STATIC request.cc)
target_link_libraries(dt_request PUBLIC dt_refs dt_target dt_buffer)

add_library(dt_prepare STATIC prepare.cc)
target_link_libraries(dt_prepare PUBLIC dt_request)

dt_fragments()
