cmake_minimum_required(VERSION 3.16)

# For a CMake project that does not use libnima. In your CMakeLists.txt:
#
#   add_subdirectory(osal)
#   add_subdirectory(rc522)
#   target_link_libraries(${CMAKE_PROJECT_NAME} nimaltd::rc522)
#
# INTERFACE on purpose, the same kind of target libnima writes: rc522.c is
# compiled as part of your own target, so it finds main.h and the HAL with your
# include paths and defines. The host tests are a project of their own, in test/.

add_library(rc522_lib INTERFACE)
add_library(nimaltd::rc522 ALIAS rc522_lib)

target_sources(rc522_lib INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src/rc522.c)
target_include_directories(rc522_lib INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_features(rc522_lib INTERFACE c_std_11)

# rc522.c waits through osal. Add it to the build as well, with
# add_subdirectory(osal), before or after this one.
target_link_libraries(rc522_lib INTERFACE nimaltd::osal)
