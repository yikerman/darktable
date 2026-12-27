dt_test(OP_cacorrectrgb values.cc dt_tiles dt_operations dt_codec)
dt_device_tests(OP_cacorrectrgb)
dt_gtk_test(OP_cacorrectrgb_PANEL panel.cc dt_panels)

add_test(NAME OP_cacorrectrgb_FINITE COMMAND test_LAWS_OPS cacorrectrgb --cases 1 --seed 352)
