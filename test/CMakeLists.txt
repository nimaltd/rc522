# The host tests, a CMake project of their own: python test/run_tests.py builds
# and runs them. The CMakeLists.txt at the top of the repository is the one for
# your application, and has nothing of the tests.
cmake_minimum_required(VERSION 3.16)
project(rc522_tests LANGUAGES C)
enable_testing()

# rc522 as the tests build it. The stub main.h stands in for your project's,
# and the osal in fake/ for the real one. rc522 reaches the RTOS only through
# osal, whose osal_pause() the test file makes a sleep to the next tick, as with
# an RTOS, or nothing, as bare metal, so there is no build per RTOS: those are
# osal's tests to run. rc522 has no settings, so there is one build.
add_library(rc522 STATIC ../src/rc522.c)
target_include_directories(rc522 PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/stub
    ${CMAKE_CURRENT_SOURCE_DIR}/fake)
target_compile_features(rc522 PUBLIC c_std_11)

# Unity is vendored in test/unity. It is third party code, so it is built as its
# own target and is deliberately left out of this project's -Werror.
add_library(unity STATIC unity/unity.c)
target_include_directories(unity PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/unity)

# The test file has an SPI, a reader and cards of its own.
add_executable(test_rc522 test_rc522.c)
target_link_libraries(test_rc522 PRIVATE rc522 unity)

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set(RC522_WARNINGS -Wall -Wextra -Wpedantic -Werror -Wundef -Wformat -Wformat-security)
    target_compile_options(rc522 PRIVATE ${RC522_WARNINGS})
    target_compile_options(test_rc522 PRIVATE ${RC522_WARNINGS})
endif()

add_test(NAME rc522 COMMAND test_rc522)
