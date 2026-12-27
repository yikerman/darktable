dt_test(OP_satcurvergb values.cc dt_operations dt_codec dt_analysis dt_curve)
dt_device_tests(OP_satcurvergb)
dt_gtk_test(OP_satcurvergb_PANEL panel.cc dt_panels)
dt_gtk_run(OP_satcurvergb_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_satcurvergb_PANEL>)
