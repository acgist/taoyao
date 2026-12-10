cmake_minimum_required(VERSION 3.16)

project(taoyao-client-native VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/utf-8> $<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>)
    # libwebrtc 是 is_component_build=false 的产物，CRT 为 MT_StaticRelease(/MT)，
    # 工程必须一致，否则 LNK2038: RuntimeLibrary 不匹配
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
    # libwebrtc 只有 release 版，Debug 配置下也强制 release 迭代器，
    # 否则 _ITERATOR_DEBUG_LEVEL 又会撞一次 LNK2038
    add_compile_definitions($<$<CONFIG:Debug>:_ITERATOR_DEBUG_LEVEL=0>)
endif()

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "构建类型" FORCE)
endif()

set(LIBWEBRTC_BINARY_PATH "${PROJECT_SOURCE_DIR}/deps/webrtc/lib" CACHE STRING "libwebrtc binary path" FORCE)
set(LIBWEBRTC_INCLUDE_PATH "${PROJECT_SOURCE_DIR}/deps/webrtc/include" CACHE STRING "libwebrtc include path" FORCE)

add_subdirectory("deps/json")
add_subdirectory("deps/libmediasoupclient")

set(SDL2_PATH "${CMAKE_SOURCE_DIR}/deps/sdl2" CACHE STRING "SDL2 Path")
set(CMAKE_PREFIX_PATH ${CMAKE_PREFIX_PATH} "${SDL2_PATH}")

find_package(SDL2 REQUIRED)

add_executable(
    ${PROJECT_NAME}
    src/Log.cpp
    src/Message.cpp
    src/TaskRunner.cpp
    src/LocalMedia.cpp
    src/MediaEngine.cpp
    src/VideoWindow.cpp
    src/RoomClient.cpp
    src/SessionClient.cpp
    src/SignalChannel.cpp
    src/TaoyaoClient.cpp
    src/main.cpp
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    mediasoupclient
    nlohmann_json::nlohmann_json
    $<TARGET_NAME_IF_EXISTS:SDL2::SDL2main>
    $<IF:$<TARGET_EXISTS:SDL2::SDL2>,SDL2::SDL2,SDL2::SDL2-static>
)

target_include_directories(
    ${PROJECT_NAME} PUBLIC
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/deps/webrtc/include"
    "${PROJECT_SOURCE_DIR}/deps/webrtc/include/third_party/abseil-cpp"
    "${PROJECT_SOURCE_DIR}/deps/libmediasoupclient/include"
    "${PROJECT_SOURCE_DIR}/deps/libmediasoupclient/deps/libsdptransform/include"
)
