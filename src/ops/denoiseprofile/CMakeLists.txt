find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(profiles "${CMAKE_SOURCE_DIR}/data/noiseprofiles.json")
set(table "${CMAKE_CURRENT_BINARY_DIR}/noiseprofiles.inc")
add_custom_command(OUTPUT "${table}"
  COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/profiles.py" "${profiles}" "${table}"
  DEPENDS profiles.py "${profiles}" VERBATIM)
add_custom_target(dt_noiseprofiles DEPENDS "${table}")
add_dependencies(dt_operation_settings dt_noiseprofiles)
set_source_files_properties(profiles.cc TARGET_DIRECTORY dt_operation_settings
  PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}")
dt_operation(denoiseprofile RGB_RESOLVE PANEL ACTIONS SOURCES profiles.cc
  KERNELS denoiseprofile_vst denoiseprofile_inverse denoiseprofile_wavelet
          denoiseprofile_threshold denoiseprofile_shrink denoiseprofile_variance nlmeans_profiled)
