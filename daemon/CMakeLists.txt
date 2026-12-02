cmake_minimum_required(VERSION 3.20)
project(saxdictationd LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(BUILD_TESTS "Build unit tests" ON)
option(ENABLE_WHISPER "Enable whisper.cpp integration" ON)
set(SAXON_PROFILE "release" CACHE STRING "Runtime profile: dev or release")
if(NOT SAXON_PROFILE MATCHES "^(dev|release)$")
    message(FATAL_ERROR "SAXON_PROFILE must be dev or release")
endif()

find_package(Threads REQUIRED)
find_package(SQLite3 REQUIRED)

set(DAEMON_SOURCES
    src/app/daemon.cpp
    src/ipc/json_fields.cpp
    src/models/disk_usage.cpp
    src/app/command_support.cpp
    src/app/commands/recording.cpp
    src/app/commands/models.cpp
    src/app/commands/audio.cpp
    src/app/commands/output.cpp
    src/app/commands/cloud.cpp
    src/app/commands/history.cpp
    src/app/status.cpp
    src/ipc/ipc_server.cpp
    src/audio/audio_capture.cpp
    src/audio/audio_device.cpp
    src/audio/audio_file.cpp
    src/audio/audio_resampler.cpp
    src/audio/coreaudio_capture.cpp
    src/audio/ffmpeg_capture.cpp
    src/session/dictation_session.cpp
    src/backends/recognition_delta.cpp
    src/providers/transcription_request.cpp
    src/session/recording_session.cpp
    src/backends/whisper/whisper_engine.cpp
    src/backends/whisper/whisper_backend.cpp
    src/output/text_injector.cpp
    src/output/microphone_key_monitor.cpp
    src/output/typing_queue.cpp
    src/output/clipboard_paste.cpp
    src/audio/microphone_permission.cpp
    src/models/model_manager.cpp
    src/storage/transcription_store.cpp
    src/backends/cloud/cloud_transcriber.cpp
    src/backends/voz/voz_engine.cpp
    src/providers/http_client.cpp
    src/config/config.cpp
)

add_library(saxdictationd_lib STATIC ${DAEMON_SOURCES})
target_include_directories(saxdictationd_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(saxdictationd_lib PRIVATE Threads::Threads SQLite3::SQLite3)
target_compile_definitions(saxdictationd_lib PRIVATE SAXON_PROFILE_NAME="${SAXON_PROFILE}")

# Input device enumeration reads the CoreAudio hardware list, and microphone
# capture drives the device's own IOProc with an AudioConverter for the sample
# rate and channel conversion Core Audio delivers natively. Cloud transcription
# posts the recording to its provider over the system's networking stack, and
# streaming transcription types text into the focused application with Quartz
# keyboard events, whose Accessibility check lives in ApplicationServices.
if(APPLE)
    enable_language(OBJCXX)
    target_sources(saxdictationd_lib PRIVATE src/audio/microphone_permission.mm)
    set_property(TARGET saxdictationd_lib PROPERTY OBJCXX_STANDARD 20)
    find_library(AVFOUNDATION_FRAMEWORK AVFoundation REQUIRED)
    target_link_libraries(saxdictationd_lib PRIVATE ${AVFOUNDATION_FRAMEWORK})
    find_library(COREAUDIO_FRAMEWORK CoreAudio)
    find_library(COREFOUNDATION_FRAMEWORK CoreFoundation)
    find_library(AUDIOTOOLBOX_FRAMEWORK AudioToolbox)
    find_library(CFNETWORK_FRAMEWORK CFNetwork)
    find_library(APPSERVICES_FRAMEWORK ApplicationServices)
    find_library(IOKIT_FRAMEWORK IOKit REQUIRED)
    if(COREAUDIO_FRAMEWORK AND COREFOUNDATION_FRAMEWORK AND AUDIOTOOLBOX_FRAMEWORK)
        target_link_libraries(saxdictationd_lib PRIVATE
            ${COREAUDIO_FRAMEWORK} ${COREFOUNDATION_FRAMEWORK} ${AUDIOTOOLBOX_FRAMEWORK})
    else()
        message(FATAL_ERROR "CoreAudio/CoreFoundation/AudioToolbox not found, so microphone capture cannot be built.")
    endif()
    if(NOT CFNETWORK_FRAMEWORK)
        message(FATAL_ERROR "CFNetwork not found, so cloud transcription cannot be built.")
    endif()
    target_link_libraries(saxdictationd_lib PRIVATE ${CFNETWORK_FRAMEWORK})
    if(NOT APPSERVICES_FRAMEWORK)
        message(FATAL_ERROR "ApplicationServices not found, so streaming transcription cannot be built.")
    endif()
    target_link_libraries(saxdictationd_lib PRIVATE ${APPSERVICES_FRAMEWORK} ${IOKIT_FRAMEWORK})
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

add_executable(saxdictationd src/app/main.cpp)
target_link_libraries(saxdictationd PRIVATE saxdictationd_lib)
add_executable(saxdictationctl ../scripts/saxdictationctl.cpp)
target_compile_definitions(saxdictationctl PRIVATE SAXON_PROFILE_NAME="${SAXON_PROFILE}")

install(TARGETS saxdictationd DESTINATION bin)

if(BUILD_TESTS)
    enable_testing()
    include_directories(${CMAKE_CURRENT_SOURCE_DIR}/src)

    add_executable(test_ipc tests/test_ipc.cpp)
    target_link_libraries(test_ipc PRIVATE saxdictationd_lib)
    add_test(NAME test_ipc COMMAND test_ipc)
    add_executable(test_microphone_permission tests/test_microphone_permission.cpp)
    target_link_libraries(test_microphone_permission PRIVATE saxdictationd_lib)
    target_compile_options(test_microphone_permission PRIVATE -UNDEBUG)
    add_test(NAME test_microphone_permission COMMAND test_microphone_permission)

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

    add_executable(test_audio_capture_diagnostics tests/test_audio_capture_diagnostics.cpp)
    add_test(NAME test_audio_capture_diagnostics COMMAND test_audio_capture_diagnostics)

    add_executable(test_audio_device tests/test_audio_device.cpp)
    target_link_libraries(test_audio_device PRIVATE saxdictationd_lib)
    add_test(NAME test_audio_device COMMAND test_audio_device)

    add_executable(test_audio_resampler tests/test_audio_resampler.cpp)
    target_link_libraries(test_audio_resampler PRIVATE saxdictationd_lib)
    add_test(NAME test_audio_resampler COMMAND test_audio_resampler)

    add_executable(test_model_storage tests/test_model_storage.cpp)
    target_link_libraries(test_model_storage PRIVATE saxdictationd_lib Threads::Threads)
    add_test(NAME test_model_storage COMMAND test_model_storage)

    add_executable(test_cloud_transcription tests/test_cloud_transcription.cpp)
    target_link_libraries(test_cloud_transcription PRIVATE saxdictationd_lib)
    add_test(NAME test_cloud_transcription COMMAND test_cloud_transcription)

    add_executable(test_stream_transcription tests/test_stream_transcription.cpp)
    target_link_libraries(test_stream_transcription PRIVATE saxdictationd_lib)
    add_test(NAME test_stream_transcription COMMAND test_stream_transcription)
    add_executable(test_typing_queue tests/test_typing_queue.cpp)
    target_link_libraries(test_typing_queue PRIVATE saxdictationd_lib)
    target_compile_options(test_typing_queue PRIVATE -UNDEBUG)
    add_test(NAME test_typing_queue COMMAND test_typing_queue)
    add_executable(test_dictation_session tests/test_dictation_session.cpp)
    target_link_libraries(test_dictation_session PRIVATE saxdictationd_lib)
    target_compile_options(test_dictation_session PRIVATE -UNDEBUG)
    add_test(NAME test_dictation_session COMMAND test_dictation_session)
    set(SAXON_TEST_WHISPER_MODEL "" CACHE FILEPATH "Optional existing Whisper model for real streaming startup regression")
    set(SAXON_TEST_WHISPER_AUDIO "" CACHE FILEPATH "Optional mono 16 kHz s16le speech fixture for real streaming regression")
    if(SAXON_TEST_WHISPER_MODEL)
        if(NOT ENABLE_WHISPER OR NOT EXISTS "${SAXON_TEST_WHISPER_MODEL}")
            message(FATAL_ERROR "SAXON_TEST_WHISPER_MODEL requires Whisper support and an existing model file")
        endif()
        add_test(NAME test_whisper_stream_startup COMMAND test_stream_transcription --model "${SAXON_TEST_WHISPER_MODEL}")
        if(SAXON_TEST_WHISPER_AUDIO)
            if(NOT EXISTS "${SAXON_TEST_WHISPER_AUDIO}")
                message(FATAL_ERROR "SAXON_TEST_WHISPER_AUDIO must be an existing PCM fixture")
            endif()
            add_test(NAME test_whisper_stream_speech COMMAND test_stream_transcription
                --model "${SAXON_TEST_WHISPER_MODEL}" --audio "${SAXON_TEST_WHISPER_AUDIO}")
        endif()
    endif()

    add_executable(test_voz_engine tests/test_voz_engine.cpp)
    target_link_libraries(test_voz_engine PRIVATE saxdictationd_lib)
    add_test(NAME test_voz_engine COMMAND test_voz_engine --run-tests)

    if(APPLE)
        add_executable(test_text_injector_permission tests/test_text_injector_permission.cpp src/output/text_injector.cpp)
        target_link_libraries(test_text_injector_permission PRIVATE ${APPSERVICES_FRAMEWORK} ${IOKIT_FRAMEWORK})
        target_compile_options(test_text_injector_permission PRIVATE -UNDEBUG)
        add_test(NAME test_text_injector_permission COMMAND test_text_injector_permission)
    endif()

    # These tests use assert; keep their checks active in Release builds too.
    foreach(test_target test_ipc test_model_manager test_store test_saxdictationctl test_daemon_recording test_audio_capture test_audio_capture_diagnostics test_audio_device test_audio_resampler test_model_storage test_cloud_transcription test_stream_transcription test_voz_engine)
        target_compile_options(${test_target} PRIVATE -UNDEBUG)
    endforeach()
endif()
