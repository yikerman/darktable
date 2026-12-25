pkg_check_modules(DT_SECRET QUIET IMPORTED_TARGET GLOBAL libsecret-1>=0.19)
option(USE_LIBSECRET "Use the desktop secret service for saved Piwigo accounts" ${DT_SECRET_FOUND})

set(class_path "${PROJECT_SOURCE_DIR}/data/latex/photobook.cls")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${class_path}")
file(READ "${class_path}" class_text)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/storage/photobook.h" CONTENT
  "inline constexpr char photobook[] = R\"photobook(@class_text@)photobook\";\n" @ONLY)

add_library(dt_share STATIC storage/share.cc storage/email.cc storage/gallery.cc storage/latex.cc storage/piwigo.cc)
target_include_directories(dt_share PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/storage")
target_link_libraries(dt_share PUBLIC dt_batch PRIVATE dt_file_ops CURL::libcurl PkgConfig::JSON_GLIB
  PkgConfig::EXIV2)
if(USE_LIBSECRET)
  if(NOT DT_SECRET_FOUND)
    message(FATAL_ERROR "USE_LIBSECRET requires libsecret-1 >= 0.19")
  endif()
  target_link_libraries(dt_share PRIVATE PkgConfig::DT_SECRET)
  target_compile_definitions(dt_share PRIVATE DT_SHARE_KEYRING)
endif()
