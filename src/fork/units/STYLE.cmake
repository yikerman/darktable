add_library(dt_style STATIC ${DT_SRC}/common/edit_style.cc)
target_link_libraries(dt_style PUBLIC dt_revision dt_browse dt_field)
dt_test(STYLE ${DT_TESTS}/STYLE/batch.cc dt_style)
