cmake_minimum_required(VERSION 3.22)
project(MyMod LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

if(ANDROID AND NOT ANDROID_ABI STREQUAL "armeabi-v7a")
    message(FATAL_ERROR "MyMod only targets 32-bit armeabi-v7a for libGTAVC.so (got: ${ANDROID_ABI})")
endif()

add_library(MyMod SHARED
    third_party/substrate/SubstrateHook.cpp
    src/gtavc_symbols.cpp
    src/gtavc_mods.cpp
    src/overlay_jni.cpp
    src/main.cpp
)

target_include_directories(MyMod PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/generated
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/substrate
)

target_compile_options(MyMod PRIVATE
    -O2
    -Wall
    -Wextra
    -Wno-unused-parameter
    -fvisibility=hidden
    -fno-exceptions
    -fno-rtti
)

target_link_options(MyMod PRIVATE
    -Wl,--exclude-libs,ALL
    -Wl,--gc-sections
)

find_library(LOG_LIB log)
find_library(ANDROID_LIB android)
find_library(EGL_LIB EGL)
find_library(GLESV2_LIB GLESv2)

target_link_libraries(MyMod PRIVATE
    ${LOG_LIB}
    ${ANDROID_LIB}
    ${EGL_LIB}
    ${GLESV2_LIB}
    dl
)
