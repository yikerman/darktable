cmake_minimum_required(VERSION 3.28)
project(darktable LANGUAGES CXX)

find_package(Halide 23 CONFIG REQUIRED)

function(dt_halide_kernels source)
  get_filename_component(family "${source}" NAME_WE)
  add_halide_generator(dt_generate_${family} SOURCES "../${source}")
  target_include_directories(dt_generate_${family} PRIVATE ../..)
endfunction()

include(../operations.cmake)
