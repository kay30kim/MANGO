# Cross-compiles mango-host for QNX 8.0 so that it can run on the target (mango-host live --local).
#   call %USERPROFILE%\qnx800\qnxsdp-env.bat
#   cmake -S host/memgov-studio -B .build/qnx-host -DCMAKE_TOOLCHAIN_FILE=host/memgov-studio/qnx-toolchain.cmake ^
#         -DMANGO_QNX_ARCH=x86_64 -DFETCHCONTENT_SOURCE_DIR_HIGHS=<HiGHS 1.16.0 source> -G "MinGW Makefiles"
#   cmake --build .build/qnx-host --target mango-host -j
# MANGO_QNX_ARCH is x86_64 or aarch64le.
if(NOT MANGO_QNX_ARCH)
  set(MANGO_QNX_ARCH x86_64)
endif()
set(CMAKE_SYSTEM_NAME QNX)
set(CMAKE_SYSTEM_PROCESSOR ${MANGO_QNX_ARCH})
set(CMAKE_C_COMPILER qcc)
set(CMAKE_CXX_COMPILER q++)
set(CMAKE_C_COMPILER_TARGET gcc_nto${MANGO_QNX_ARCH})
set(CMAKE_CXX_COMPILER_TARGET gcc_nto${MANGO_QNX_ARCH}_cxx)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
