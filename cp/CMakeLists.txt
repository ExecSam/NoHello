# NoHello credential provider. Alternative to build.cmd:
#   cmake -S cp -B build -A x64 && cmake --build build --config Release
cmake_minimum_required(VERSION 3.20)
project(NoHelloCP LANGUAGES CXX RC)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "NoHelloCP must be built for x64")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT: LogonUI must not depend on a VC++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(NOHELLO_BUILD_TESTHOST "Build NoHelloCP_test.dll + testhost.exe" ON)

set(NOHELLO_SOURCES Dll.cpp NoHelloProvider.cpp NoHelloCredential.cpp helpers.cpp)
set(NOHELLO_COMPILE_OPTIONS /W4 /WX /permissive- /EHsc /GS /guard:cf /sdl /utf-8)
set(NOHELLO_DEFINES UNICODE _UNICODE _WIN32_WINNT=0x0A00)
set(NOHELLO_LIBS advapi32 secur32 ole32 user32 gdi32 uuid)
set(NOHELLO_LINK_OPTIONS /GUARD:CF /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA)

function(nohello_cp target)
  add_library(${target} SHARED ${NOHELLO_SOURCES} resource.rc NoHelloCP.def)
  target_compile_options(${target} PRIVATE ${NOHELLO_COMPILE_OPTIONS})
  target_compile_definitions(${target} PRIVATE ${NOHELLO_DEFINES} ${ARGN})
  target_link_libraries(${target} PRIVATE ${NOHELLO_LIBS})
  target_link_options(${target} PRIVATE ${NOHELLO_LINK_OPTIONS})
endfunction()

nohello_cp(NoHelloCP)

if(NOHELLO_BUILD_TESTHOST)
  nohello_cp(NoHelloCP_test NOHELLO_TESTHOST)   # never deploy this one
  add_executable(testhost testhost/testhost.cpp)
  target_compile_options(testhost PRIVATE ${NOHELLO_COMPILE_OPTIONS})
  target_compile_definitions(testhost PRIVATE ${NOHELLO_DEFINES})
  target_link_libraries(testhost PRIVATE ${NOHELLO_LIBS})
endif()
