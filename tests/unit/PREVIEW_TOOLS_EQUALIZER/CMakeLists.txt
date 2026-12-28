dt_gtk_test(PREVIEW_TOOLS_EQUALIZER panel.cc dt_panels dt_dispatch)
dt_gtk_run(PREVIEW_TOOLS_EQUALIZER_2X env GDK_SCALE=2 $<TARGET_FILE:test_PREVIEW_TOOLS_EQUALIZER>)
dt_test(PREVIEW_TOOLS_DIAGNOSTICS diagnostics.cc dt_dispatch dt_operations)
