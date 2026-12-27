add_library(dt_hdr_merge STATIC hdr_alignment.cc)
target_link_libraries(dt_hdr_merge PUBLIC dt_grid dt_camera_facts dt_queue PRIVATE
  dt_hl_sensor_codes_cpu dt_hl_rawprepare_mosaic_cpu dt_hl_hdr_accumulate_cpu)

option(USE_OPENCV "Align HDR brackets with OpenCV" ON)
if(USE_OPENCV)
  find_package(OpenCV QUIET COMPONENTS core imgproc features2d flann calib3d)
  if(OpenCV_FOUND)
    target_compile_definitions(dt_hdr_merge PRIVATE DT_HDR_OPENCV=1)
    target_include_directories(dt_hdr_merge SYSTEM PRIVATE ${OpenCV_INCLUDE_DIRS})
    target_link_libraries(dt_hdr_merge PRIVATE ${OpenCV_LIBS} dt_hl_hdr_proxy_cpu dt_hl_hdr_warp_cpu)
  endif()
endif()
