dt_test(OP_retouch_TOOL tool.cc dt_session dt_operation_specs)
dt_test(OP_retouch values.cc dt_tiles dt_operations dt_codec dt_commands)
dt_device_tests(OP_retouch)
dt_gtk_test(OP_retouch_PANEL panel.cc dt_darkroom TIFF::TIFF)
