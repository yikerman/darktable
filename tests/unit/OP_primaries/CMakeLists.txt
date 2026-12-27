dt_test(OP_primaries values.cc dt_operations dt_codec)
# near-collinear primaries amplify any scalar and vector rounding differences
add_test(NAME OP_primaries_WINDOW COMMAND test_LAWS_OPS primaries --cases 1 --seed 4208)
dt_gtk_test(OP_primaries_PANEL panel.cc dt_panels)
dt_gtk_run(OP_primaries_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_primaries_PANEL>)
