add_library(dt_prepare STATIC ${DT_SRC}/develop/render/prepare.cc)
target_link_libraries(dt_prepare PUBLIC dt_request)
dt_test(PREPARE ${DT_TESTS}/PREPARE/plan.cc dt_prepare)
