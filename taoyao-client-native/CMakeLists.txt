cmake_minimum_required(VERSION 3.22.0)

project(taoyao-client-native VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/utf-8> $<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>)
    # libwebrtc是release静态库
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
    # set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_definitions($<$<CONFIG:Debug>:_ITERATOR_DEBUG_LEVEL=0> $<$<CONFIG:Debug>:NDEBUG>)
endif()

if(CMAKE_HOST_UNIX)
    set(CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG} -O0 -g")
    set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -O0 -g")
    set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -O2")
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -O2")
endif()

set(SDL2_PATH "${CMAKE_SOURCE_DIR}/deps/sdl2" CACHE STRING "SDL2 Path" FORCE)
set(WebRTC_PATH "${PROJECT_SOURCE_DIR}/deps/webrtc" CACHE STRING "WebRTC_PATH Path" FORCE)
set(CRYPTOPP_PATH "${CMAKE_SOURCE_DIR}/deps/cryptopp" CACHE STRING "CRYPTOPP Path" FORCE)

set(LIBWEBRTC_BINARY_PATH "${WebRTC_PATH}/lib" CACHE STRING "libwebrtc binary path" FORCE)
set(LIBWEBRTC_INCLUDE_PATH "${WebRTC_PATH}/include" CACHE STRING "libwebrtc include path" FORCE)

add_subdirectory("deps/json")
add_subdirectory("deps/libmediasoupclient")

set(CMAKE_PREFIX_PATH ${CMAKE_PREFIX_PATH} "${SDL2_PATH}" "${CRYPTOPP_PATH}")

find_package(SDL2 REQUIRED)
find_package(CryptoPP REQUIRED)

add_compile_definitions(
    TAOYAO_VERSION="${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}.${PROJECT_VERSION_PATCH}"
    TAOYAO_VERSION_COMMA=${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0
)

set(
    TAOYAO_SRCS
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

if(MSVC)
    list(APPEND TAOYAO_SRCS res/win.rc)
endif()

add_executable(
    ${PROJECT_NAME}
    ${TAOYAO_SRCS}
)

target_link_libraries(
    ${PROJECT_NAME} PRIVATE
    mediasoupclient
    cryptopp::cryptopp
    nlohmann_json::nlohmann_json
    $<TARGET_NAME_IF_EXISTS:SDL2::SDL2main>
    $<IF:$<TARGET_EXISTS:SDL2::SDL2>,SDL2::SDL2,SDL2::SDL2-static>
)

if(MSVC)
    target_link_libraries(
        ${PROJECT_NAME} PRIVATE 
        dxgi
        d3d11
        msdmo
        winmm
        dwmapi
        amstrmid
        dmoguids
        iphlpapi
        strmiids
        wmcodecdspuuid
    )
endif()

target_include_directories(
    ${PROJECT_NAME} PUBLIC
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/deps/webrtc/include"
    "${PROJECT_SOURCE_DIR}/deps/webrtc/include/third_party/abseil-cpp"
    "${PROJECT_SOURCE_DIR}/deps/libmediasoupclient/include"
    "${PROJECT_SOURCE_DIR}/deps/libmediasoupclient/deps/libsdptransform/include"
)

set_target_properties("sdptransform" PROPERTIES FOLDER "deps")
set_target_properties("mediasoupclient" PROPERTIES FOLDER "deps")
set_target_properties("test_sdptransform" PROPERTIES FOLDER "deps")
set_target_properties("sdptransform_readme_helper" PROPERTIES FOLDER "deps")

if(MSVC)
    file(GLOB SDL2_DLLS_DEBUG "${SDL2_PATH}/debug/bin/*.dll")
    file(GLOB SDL2_DLLS_RELEASE "${SDL2_PATH}/bin/*.dll")
    add_custom_command(
        TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<IF:$<CONFIG:Debug>,${SDL2_DLLS_DEBUG},${SDL2_DLLS_RELEASE}> "$<TARGET_FILE_DIR:${PROJECT_NAME}>"
        COMMAND_EXPAND_LISTS
        COMMENT "copy-sdl-dlls"
        VERBATIM
    )
endif()
