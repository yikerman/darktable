# what must not compile, and the laws of coordinates
dt_test(IR_SOUND_COORDS coords.cc dt_grid)
dt_test(IR_SOUND_DEFINITION definition.cc dt_fields)
dt_test(IR_SOUND_EDITS edits.cc dt_codec dt_operation_specs)
dt_test(IR_SOUND_STACK stack.cc dt_codec dt_cpu dt_operations)
# defines its own operations in place of the generated lists
dt_test(IR_SOUND_WARP warp.cc dt_tiles dt_cache dt_operation_code)
target_sources(test_IR_SOUND_WARP PRIVATE operations.cc)
dt_device_kernels(test_IR_SOUND_WARP liquify)
dt_device_tests(IR_SOUND_WARP)
# what a request can ask for, on a device as well
dt_test(IR_SOUND_DEVICE device.cc dt_tiles dt_operations dt_input_image TIFF::TIFF)
dt_device_tests(IR_SOUND_DEVICE)
dt_test(IR_SOUND_COLOR color.cc dt_codec dt_cpu dt_operations dt_input_image TIFF::TIFF)
