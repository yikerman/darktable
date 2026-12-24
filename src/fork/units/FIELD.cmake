add_library(dt_field STATIC ${DT_SRC}/develop/exposure_edit.cc)
dt_test(FIELD ${DT_TESTS}/FIELD/correction.cc dt_field)
