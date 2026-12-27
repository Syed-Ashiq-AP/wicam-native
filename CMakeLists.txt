cmake_minimum_required(VERSION 3.25)
project(WiCamNative VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(WICAM_BUILD_TESTS "Build unit tests" ON)
option(WICAM_BUILD_WINDOWS_SENDER "Build Windows sender targets" OFF)
option(WICAM_BUILD_LINUX_RECEIVER "Build Linux receiver targets" ON)
option(WICAM_ENABLE_PIPEWIRE "Build native PipeWire virtual source support when available" ON)

find_package(OpenSSL REQUIRED)
find_package(LibDataChannel CONFIG QUIET)

add_library(wicam_core
    src/core/media_profile.cpp
    src/core/protocol.cpp
    src/media/video_frame.cpp
    src/media/audio_frame.cpp
    src/windows/capture/common.cpp
)
add_library(wicam::core ALIAS wicam_core)
target_include_directories(wicam_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(wicam_core PUBLIC cxx_std_20)
target_link_libraries(wicam_core PUBLIC OpenSSL::Crypto)

if(WICAM_BUILD_TESTS)
    enable_testing()
    find_package(GTest CONFIG QUIET)
    if(TARGET GTest::gtest)
        add_executable(wicam_core_tests tests/core_test.cpp)
        target_link_libraries(wicam_core_tests PRIVATE wicam::core GTest::gtest_main)
        add_test(NAME wicam_core_tests COMMAND wicam_core_tests)
    else()
        message(STATUS "GoogleTest not found; tests will not be built")
    endif()
endif()

if(WICAM_BUILD_LINUX_RECEIVER AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(PkgConfig REQUIRED)
    find_package(Threads REQUIRED)
    find_package(LibDataChannel CONFIG REQUIRED)

    pkg_check_modules(AVCODEC REQUIRED libavcodec)
    pkg_check_modules(AVUTIL REQUIRED libavutil)
    pkg_check_modules(SWSCALE REQUIRED libswscale)
    if(WICAM_ENABLE_PIPEWIRE)
        pkg_check_modules(PIPEWIRE QUIET libpipewire-0.3)
    endif()

    if(NOT TARGET LibDataChannel::LibDataChannel)
        message(FATAL_ERROR "LibDataChannel CMake target is required for Linux receiver")
    endif()

    add_library(wicam_linux
        src/linux/receiver/discovery.cpp
        src/linux/v4l2/v4l2_writer.cpp
        src/networking/signaling.cpp
        src/media/h264.cpp
        src/media/frame_output.cpp
        src/media/audio_output.cpp
        src/media/opus.cpp
        src/linux/pipewire/pipewire_audio_source.cpp
    )
    target_include_directories(wicam_linux PUBLIC include
            ${AVCODEC_INCLUDE_DIRS} ${AVUTIL_INCLUDE_DIRS} ${SWSCALE_INCLUDE_DIRS})
    target_link_libraries(wicam_linux PUBLIC wicam::core Threads::Threads
            LibDataChannel::LibDataChannel
            ${AVCODEC_LINK_LIBRARIES} ${AVUTIL_LINK_LIBRARIES} ${SWSCALE_LINK_LIBRARIES})
    if(PIPEWIRE_FOUND)
        target_include_directories(wicam_linux PRIVATE ${PIPEWIRE_INCLUDE_DIRS})
        target_link_libraries(wicam_linux PUBLIC ${PIPEWIRE_LINK_LIBRARIES})
        target_compile_definitions(wicam_linux PUBLIC WICAM_HAS_PIPEWIRE=1)
    else()
        message(STATUS "PipeWire development files not found; virtual source will report unavailable")
    endif()

    add_executable(wicam-receiver src/linux/receiver/main.cpp)
    target_link_libraries(wicam-receiver PRIVATE wicam_linux wicam::core)

    add_executable(wicam-webrtc-demo src/networking/webrtc_demo.cpp)
    target_link_libraries(wicam-webrtc-demo PRIVATE wicam_linux wicam::core)

    if(WICAM_BUILD_TESTS AND TARGET GTest::gtest_main)
        add_executable(wicam_webrtc_tests tests/webrtc_negotiation_test.cpp)
        target_link_libraries(wicam_webrtc_tests PRIVATE wicam_linux LibDataChannel::LibDataChannel GTest::gtest_main)
        add_test(NAME wicam_webrtc_tests COMMAND wicam_webrtc_tests)
        set_tests_properties(wicam_webrtc_tests PROPERTIES TIMEOUT 15 ENVIRONMENT "WICAM_RTC_DEBUG=1")

        add_executable(wicam_video_output_tests tests/video_output_test.cpp)
        target_link_libraries(wicam_video_output_tests PRIVATE wicam_linux GTest::gtest_main)
        add_test(NAME wicam_video_output_tests COMMAND wicam_video_output_tests)
        set_tests_properties(wicam_video_output_tests PROPERTIES TIMEOUT 15)

        add_executable(wicam_audio_tests tests/audio_transport_test.cpp)
        target_link_libraries(wicam_audio_tests PRIVATE wicam_linux GTest::gtest_main)
        add_test(NAME wicam_audio_tests COMMAND wicam_audio_tests)
        set_tests_properties(wicam_audio_tests PROPERTIES TIMEOUT 15)
    endif()
endif()

if(WICAM_BUILD_WINDOWS_SENDER AND CMAKE_SYSTEM_NAME STREQUAL "Windows")
    find_package(LibDataChannel CONFIG REQUIRED)
    set(WICAM_FFMPEG_ROOT "" CACHE PATH "FFmpeg development package root for the Windows sender")
    find_path(WICAM_FFMPEG_INCLUDE_DIR libavcodec/avcodec.h
        HINTS "${WICAM_FFMPEG_ROOT}" PATH_SUFFIXES include REQUIRED)
    foreach(component avcodec avutil swscale)
        find_library(WICAM_${component}_LIBRARY NAMES ${component}
            HINTS "${WICAM_FFMPEG_ROOT}" PATH_SUFFIXES lib bin REQUIRED)
    endforeach()

    add_library(wicam_windows
        src/windows/capture/media_foundation_capture.cpp
        src/windows/capture/wasapi_capture.cpp
        src/media/h264.cpp
        src/media/opus.cpp
        src/networking/signaling.cpp
    )
    target_include_directories(wicam_windows PUBLIC include "${WICAM_FFMPEG_INCLUDE_DIR}")
    target_compile_features(wicam_windows PUBLIC cxx_std_20)
    target_link_libraries(wicam_windows PUBLIC wicam::core
        LibDataChannel::LibDataChannel
        "${WICAM_avcodec_LIBRARY}" "${WICAM_avutil_LIBRARY}" "${WICAM_swscale_LIBRARY}"
        mfplat mfreadwrite mf mfuuid ole32 avrt oleaut32 propsys ksuser ws2_32)

    add_executable(wicam-sender src/windows/sender/main.cpp)
    target_link_libraries(wicam-sender PRIVATE wicam_windows wicam::core)
endif()
