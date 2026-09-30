cmake_minimum_required(VERSION 3.20)
project(saxdictationd LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(BUILD_TESTS "Build unit tests" ON)
option(ENABLE_WHISPER "Enable whisper.cpp integration" ON)

find_package(Threads REQUIRED)
find_package(SQLite3 REQUIRED)

set(DAEMON_SOURCES
    src/daemon.cpp
    src/ipc_server.cpp
    src/audio_capture.cpp
    src/audio_device.cpp
    src/audio_file.cpp
    src/recording_session.cpp
    src/whisper_engine.cpp
    src/model_manager.cpp
    src/transcription_store.cpp
    src/config.cpp
)

add_library(saxdictationd_lib STATIC ${DAEMON_SOURCES})
target_include_directories(saxdictationd_lib PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(saxdictationd_lib PRIVATE Threads::Threads SQLite3::SQLite3)

# Input device enumeration reads the CoreAudio hardware list.
if(APPLE)
    find_library(COREAUDIO_FRAMEWORK CoreAudio)
    find_library(COREFOUNDATION_FRAMEWORK CoreFoundation)
    if(COREAUDIO_FRAMEWORK AND COREFOUNDATION_FRAMEWORK)
        target_link_libraries(saxdictationd_lib PRIVATE ${COREAUDIO_FRAMEWORK} ${COREFOUNDATION_FRAMEWORK})
    else()
        message(FATAL_ERROR "CoreAudio/CoreFoundation not found, so microphone selection cannot be built.")
    endif()
endif()

if(ENABLE_WHISPER)
    set(WHISPER_ROOT "$ENV{HOME}/whisper.cpp" CACHE PATH "whisper.cpp checkout or install prefix")
    find_path(WHISPER_INCLUDE_DIR whisper.h HINTS "${WHISPER_ROOT}/include")
    find_path(GGML_INCLUDE_DIR ggml.h HINTS "${WHISPER_ROOT}/ggml/include" "${WHISPER_ROOT}/include")
    find_library(WHISPER_LIBRARY whisper HINTS "${WHISPER_ROOT}/build/bin" "${WHISPER_ROOT}/build/src" "${WHISPER_ROOT}/lib")
    if(NOT WHISPER_INCLUDE_DIR OR NOT GGML_INCLUDE_DIR OR NOT WHISPER_LIBRARY)
        message(FATAL_ERROR "whisper.cpp headers/library missing. Set -DWHISPER_ROOT=/path/to/whisper.cpp or explicitly use -DENABLE_WHISPER=OFF for a stub build.")
    endif()
    message(STATUS "Using whisper.cpp: ${WHISPER_LIBRARY}")
    target_include_directories(saxdictationd_lib PRIVATE ${WHISPER_INCLUDE_DIR} ${GGML_INCLUDE_DIR})
    target_compile_definitions(saxdictationd_lib PRIVATE HAS_WHISPER)
    target_link_libraries(saxdictationd_lib PRIVATE ${WHISPER_LIBRARY})
endif()

add_executable(saxdictationd src/main.cpp)
target_link_libraries(saxdictationd PRIVATE saxdictationd_lib)
add_executable(saxdictationctl ../scripts/saxdictationctl.cpp)

install(TARGETS saxdictationd DESTINATION bin)

if(BUILD_TESTS)
    enable_testing()
    include_directories(${CMAKE_CURRENT_SOURCE_DIR}/src)

    add_executable(test_ipc tests/test_ipc.cpp)
    target_link_libraries(test_ipc PRIVATE saxdictationd_lib)
    add_test(NAME test_ipc COMMAND test_ipc)

    add_executable(test_model_manager tests/test_model_manager.cpp)
    target_link_libraries(test_model_manager PRIVATE saxdictationd_lib)
    add_test(NAME test_model_manager COMMAND test_model_manager)

    add_executable(test_store tests/test_store.cpp)
    target_link_libraries(test_store PRIVATE saxdictationd_lib)
    add_test(NAME test_store COMMAND test_store)

    add_executable(test_saxdictationctl ../scripts/tests/test_saxdictationctl.cpp)
    target_link_libraries(test_saxdictationctl PRIVATE Threads::Threads)
    add_test(NAME test_saxdictationctl COMMAND test_saxdictationctl)

    add_executable(test_daemon_recording tests/test_daemon_recording.cpp)
    target_link_libraries(test_daemon_recording PRIVATE saxdictationd_lib Threads::Threads)
    add_test(NAME test_daemon_recording COMMAND test_daemon_recording)

    add_executable(test_audio_capture tests/test_audio_capture.cpp)
    target_link_libraries(test_audio_capture PRIVATE saxdictationd_lib Threads::Threads)
    add_test(NAME test_audio_capture COMMAND test_audio_capture)

    add_executable(test_audio_device tests/test_audio_device.cpp)
    target_link_libraries(test_audio_device PRIVATE saxdictationd_lib Threads::Threads)
    add_test(NAME test_audio_device COMMAND test_audio_device)

    add_executable(test_model_storage tests/test_model_storage.cpp)
    target_link_libraries(test_model_storage PRIVATE saxdictationd_lib Threads::Threads)
    add_test(NAME test_model_storage COMMAND test_model_storage)

    # These tests use assert; keep their checks active in Release builds too.
    foreach(test_target test_ipc test_model_manager test_store test_saxdictationctl test_daemon_recording test_audio_capture test_audio_device test_model_storage)
        target_compile_options(${test_target} PRIVATE -UNDEBUG)
    endforeach()
endif()
