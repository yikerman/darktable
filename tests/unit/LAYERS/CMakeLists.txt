find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(uses "")
foreach(layer IN LISTS dt_layers)
  list(JOIN dt_uses_${layer} "," lower)
  list(APPEND uses "${layer}:${lower}")
endforeach()
add_test(NAME LAYERS COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/layers.py" "${DT_SRC}"
  --uses ${uses} --panel "${dt_panel_files}" --exceptions ${dt_layer_exceptions}
  --cmake "${CMAKE_COMMAND}" --table "${PROJECT_SOURCE_DIR}/cmake/layers.cmake")
