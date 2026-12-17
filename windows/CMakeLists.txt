cmake_minimum_required(VERSION 3.20)
project(camic CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")  # no VC++ redistributable needed
add_compile_definitions(UNICODE _UNICODE NOMINMAX _WIN32_WINNT=0x0A00)

add_executable(camic WIN32 camic.cpp)
target_link_libraries(camic ws2_32 ole32 mfplat mfuuid mfsensorgroup wmcodecdspuuid)

add_library(camic_vcam SHARED vcam.cpp vcam.def)
target_link_libraries(camic_vcam ole32 advapi32 mfplat mfuuid)

enable_testing()
add_executable(core_test core_test.cpp)
add_test(NAME core_test COMMAND core_test)
