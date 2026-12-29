pkg_check_modules(DT_ORT QUIET libonnxruntime>=1.22)
option(USE_AI "Use the system ONNX Runtime for inference" ${DT_ORT_FOUND})

add_library(dt_ai STATIC ai/backend.cc ai/models.cc)
target_link_libraries(dt_ai PUBLIC dt_material dt_queue PRIVATE PkgConfig::JSON_GLIB CURL::libcurl)
if(USE_AI)
  if(NOT DT_ORT_FOUND)
    message(FATAL_ERROR "USE_AI requires a system libonnxruntime >= 1.22")
  endif()
  find_library(dt_ort_library onnxruntime HINTS ${DT_ORT_LIBRARY_DIRS} REQUIRED)
  target_compile_definitions(dt_ai PRIVATE DT_ORT_LIBRARY="${dt_ort_library}")
  target_include_directories(dt_ai SYSTEM PRIVATE ${DT_ORT_INCLUDE_DIRS})
  target_link_libraries(dt_ai PRIVATE ${CMAKE_DL_LIBS} dt_hl_tensor_pack_cpu dt_hl_tensor_unpack_cpu)
endif()

option(USE_LIBARCHIVE "Support compressed AI model packages" ON)
if(USE_LIBARCHIVE)
  find_package(LibArchive QUIET)
  if(LibArchive_FOUND)
    target_compile_definitions(dt_ai PRIVATE DT_AI_ARCHIVES=1)
    target_link_libraries(dt_ai PRIVATE LibArchive::LibArchive)
  endif()
endif()

add_library(dt_restore STATIC ai/restore.cc ai/segmentation.cc)
target_link_libraries(dt_restore PUBLIC dt_ai dt_grid PRIVATE PkgConfig::GLIB
  dt_hl_ai_pack_cpu dt_hl_ai_unpack_cpu dt_hl_ai_recover_cpu dt_hl_ai_shadows_cpu
  dt_hl_ai_linear_boost_cpu dt_hl_ai_linear_pack_cpu dt_hl_ai_linear_unpack_cpu
  dt_hl_ai_bayer_codes_cpu dt_hl_ai_bayer_pack_cpu dt_hl_ai_bayer_unpack_cpu dt_hl_ai_encode_cpu dt_hl_ai_decode_cpu
  dt_hl_ai_guide_cpu dt_hl_ai_native_cpu dt_hl_ai_classify_cpu dt_hl_ai_keep_cpu
  dt_hl_ai_vertical_cpu dt_hl_ai_peak_cpu dt_hl_mask_range_cpu)
