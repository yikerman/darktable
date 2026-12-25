# what must not compile, and the laws of coordinates
dt_test(IR_SOUND_COORDS coords.cc dt_grid)
dt_test(IR_SOUND_DEFINITION definition.cc dt_fields)
# defines its own operations in place of the generated lists
dt_test(IR_SOUND_WARP warp.cc dt_tiles dt_cache dt_operation_code)
target_sources(test_IR_SOUND_WARP PRIVATE operations.cc)
dt_device_kernels(test_IR_SOUND_WARP liquify)
dt_device_tests(IR_SOUND_WARP)
