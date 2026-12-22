# build the compiler used by the generators, outside darktable's install tree
cmake_minimum_required(VERSION 3.28)

set(revision 6e4f6288e54e1024f96b915ccbf87ebfc94faf87)
file(TO_CMAKE_PATH "${CMAKE_ARGV3}" prefix)
if(NOT prefix)
  message(FATAL_ERROR "usage: cmake -P build-halide.cmake <install-prefix>")
endif()
cmake_path(ABSOLUTE_PATH prefix NORMALIZE)
set(work "${prefix}-build")
set(src "${work}/src")

if(NOT EXISTS "${src}/CMakeLists.txt")
  execute_process(COMMAND git init --quiet "${src}" COMMAND_ERROR_IS_FATAL ANY)
  execute_process(COMMAND git -C "${src}" fetch --depth 1 https://github.com/halide/Halide.git "${revision}"
                  COMMAND_ERROR_IS_FATAL ANY)
  execute_process(COMMAND git -C "${src}" checkout --quiet --detach "${revision}"
                  COMMAND_ERROR_IS_FATAL ANY)
endif()
execute_process(COMMAND git -C "${src}" rev-parse HEAD OUTPUT_VARIABLE head
                OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT head STREQUAL revision)
  message(FATAL_ERROR "expected Halide ${revision}, found ${head} in ${src}")
endif()

# Halide's lockfile pins prebuilt LLVM and Clang for each generator host
if(NOT DEFINED ENV{Halide_LLVM_ROOT})
  cmake_host_system_information(RESULT arch QUERY OS_PLATFORM)
  if(CMAKE_HOST_WIN32)
    # the Windows generators run as x64 even when emitting ARM64 objects
    set(platform win_amd64)
  elseif(CMAKE_HOST_APPLE)
    set(platform macosx_11_0_${arch})
  else()
    set(platform manylinux_2_27_${arch}.manylinux_2_28_${arch})
  endif()
  file(STRINGS "${src}/uv.lock" wheel REGEX "/halide_llvm-23.1.6-py3-none-${platform}.whl")
  if(NOT wheel MATCHES [[url = "([^"]+)", hash = "sha256:([a-f0-9]+)"]])
    message(FATAL_ERROR "no pinned LLVM package for ${platform}")
  endif()
  file(DOWNLOAD "${CMAKE_MATCH_1}" "${work}/llvm.whl" EXPECTED_HASH "SHA256=${CMAKE_MATCH_2}" TLS_VERIFY ON)
  file(ARCHIVE_EXTRACT INPUT "${work}/llvm.whl" DESTINATION "${work}/llvm")
  set(ENV{Halide_LLVM_ROOT} "${work}/llvm/halide_llvm/data")
endif()

if(CMAKE_HOST_WIN32)
  set(host_args -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL
                -DHalide_HOST_TARGET=x86-64-windows -DHalide_CMAKE_TARGET=x86-64-windows)
endif()

execute_process(
  COMMAND "${CMAKE_COMMAND}" -S "${src}" -B "${work}/build" -G Ninja
          -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=${prefix}" -DCMAKE_INSTALL_LIBDIR=lib
          ${host_args} -DBUILD_SHARED_LIBS=ON
          -DHalide_WASM_BACKEND=OFF -DHalide_LLVM_SHARED_LIBS=OFF
          -DWITH_AUTOSCHEDULERS=OFF -DWITH_PYTHON_BINDINGS=OFF -DWITH_SERIALIZATION=OFF
          -DWITH_TESTS=OFF -DWITH_TUTORIALS=OFF -DWITH_UTILS=OFF
  COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/build" --target install
                COMMAND_ERROR_IS_FATAL ANY)
