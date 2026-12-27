dt_gtk_test(HANDOFF_PRINT print.cc dt_print_view dt_import TIFF::TIFF)
dt_gtk_run(HANDOFF_STYLE $<TARGET_FILE:test_HANDOFF_PRINT> style)
