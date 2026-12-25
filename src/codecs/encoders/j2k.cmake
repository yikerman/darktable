option(USE_OPENJPEG "Use OpenJPEG for JPEG 2000 export" ON)
if(USE_OPENJPEG)
  # earlier JP2 writers do not reliably embed the selected ICC profile
  pkg_check_modules(DT_J2K QUIET IMPORTED_TARGET GLOBAL libopenjp2>=2.5.4)
  if(DT_J2K_FOUND)
    dt_encoder(j2k PkgConfig::DT_J2K dt_hl_jp2_u8_cpu dt_hl_jp2_u16_cpu)
  endif()
endif()
