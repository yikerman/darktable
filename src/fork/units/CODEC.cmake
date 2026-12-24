add_library(dt_codec STATIC ${DT_SRC}/common/edit_codec.cc)
target_link_libraries(dt_codec PUBLIC dt_order)
dt_test(CODEC ${DT_TESTS}/CODEC/codec.cc dt_codec)
