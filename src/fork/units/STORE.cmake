find_package(PkgConfig REQUIRED)
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3>=3.38)

add_library(dt_store STATIC ${DT_SRC}/common/catalog_store.cc ${DT_SRC}/common/catalog_schema/steps.cc)
target_link_libraries(dt_store PUBLIC PkgConfig::SQLITE3)
dt_test(STORE ${DT_TESTS}/STORE/store.cc dt_store)
