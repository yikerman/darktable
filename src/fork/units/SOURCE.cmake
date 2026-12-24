find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0)

add_library(dt_source STATIC ${DT_SRC}/common/source.cc)
target_link_libraries(dt_source PRIVATE PkgConfig::GLIB)
dt_test(SOURCE ${DT_TESTS}/SOURCE/source.cc dt_source)
