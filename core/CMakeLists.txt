cmake_minimum_required(VERSION 3.24)
project(NFSProStreetTASCore LANGUAGES CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "NFSProStreet.TAScore.dll MUST be compiled as 32-bit (x86 / Win32) to match nfs.exe!")
endif()

add_library(NFSProStreet.TAScore SHARED
    src/DllMain.cpp
    src/Hooks.cpp
    src/StateSync.cpp
)

target_include_directories(NFSProStreet.TAScore PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../shared"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_features(NFSProStreet.TAScore PRIVATE cxx_std_20)
target_compile_definitions(NFSProStreet.TAScore PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)

if(MSVC)
    target_compile_options(NFSProStreet.TAScore PRIVATE /W4 /MP)
endif()

set_target_properties(NFSProStreet.TAScore PROPERTIES
    OUTPUT_NAME "NFSProStreet.TAScore"
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../bin"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_SOURCE_DIR}/../bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_SOURCE_DIR}/../bin"
)
