add_library(dt_request STATIC ${DT_SRC}/develop/render/request.cc)
target_link_libraries(dt_request PUBLIC dt_refs dt_target dt_buffer dt_field)
dt_test(REQUEST ${DT_TESTS}/REQUEST/capture.cc dt_request)
