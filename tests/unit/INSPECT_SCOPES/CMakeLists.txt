dt_gtk_test(INSPECT_SCOPES scopes.cc dt_darkroom TIFF::TIFF dt_hl_scope_wave_cpu
  dt_hl_scope_coordinates_cpu dt_hl_vectorscope_cpu dt_hl_scope_average_cpu)
dt_gtk_run(INSPECT_SCOPES_2X env GDK_SCALE=2 $<TARGET_FILE:test_INSPECT_SCOPES>)
