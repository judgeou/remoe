cmake_minimum_required(VERSION 3.24)

if(POLICY CMP0144)
    cmake_policy(SET CMP0144 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0144 NEW)
endif()

project(remoe_host VERSION 0.8.21 LANGUAGES C CXX RC)

include(CTest)

if(NOT WIN32)
    message(FATAL_ERROR "remoe_host currently supports Windows only")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(LIBDATACHANNEL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libdatachannel-0.24.5"
    CACHE PATH "Path to libdatachannel source")
set(MBEDTLS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls-3.6.7"
    CACHE PATH "Path to Mbed TLS source used by libdatachannel")

foreach(required_file
        "${LIBDATACHANNEL_ROOT}/CMakeLists.txt"
        "${LIBDATACHANNEL_ROOT}/include/rtc/rtc.hpp"
        "${LIBDATACHANNEL_ROOT}/deps/libjuice/CMakeLists.txt"
        "${LIBDATACHANNEL_ROOT}/deps/libsrtp/CMakeLists.txt"
        "${LIBDATACHANNEL_ROOT}/deps/plog/CMakeLists.txt"
        "${LIBDATACHANNEL_ROOT}/deps/usrsctp/CMakeLists.txt"
        "${MBEDTLS_ROOT}/CMakeLists.txt")
    if(NOT EXISTS "${required_file}")
        message(FATAL_ERROR "Missing libdatachannel dependency file: ${required_file}")
    endif()
endforeach()

# Build the cryptographic backend in-tree so developers do not need a separate
# OpenSSL SDK. Only the three Mbed TLS libraries required by libdatachannel are
# enabled; its command-line programs and tests remain out of the remoe build.
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_USER_CONFIG_FILE
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/remoe_mbedtls_user_config.h"
    CACHE FILEPATH "Mbed TLS features required by libdatachannel" FORCE)
add_subdirectory("${MBEDTLS_ROOT}" third_party/mbedtls EXCLUDE_FROM_ALL)

# libdatachannel and its bundled libSRTP use two generations of Mbed TLS CMake
# target/variable names. Provide both without modifying the vendored projects.
add_library(MbedTLS::MbedTLS ALIAS mbedtls)
add_library(MbedTLS::MbedX509 ALIAS mbedx509)
add_library(MbedTLS::MbedCrypto ALIAS mbedcrypto)
set(MbedTLS_INCLUDE_DIR "${MBEDTLS_ROOT}/include" CACHE PATH "" FORCE)
set(MbedTLS_LIBRARY mbedtls CACHE STRING "" FORCE)
set(MbedX509_LIBRARY mbedx509 CACHE STRING "" FORCE)
set(MbedCrypto_LIBRARY mbedcrypto CACHE STRING "" FORCE)
set(MBEDTLS_INCLUDE_DIRS "${MBEDTLS_ROOT}/include" CACHE PATH "" FORCE)
set(MBEDTLS_LIBRARY mbedtls CACHE STRING "" FORCE)
set(MBEDX509_LIBRARY mbedx509 CACHE STRING "" FORCE)
set(MBEDCRYPTO_LIBRARY mbedcrypto CACHE STRING "" FORCE)
set(MBEDTLS_LIBRARIES "mbedtls;mbedx509;mbedcrypto" CACHE STRING "" FORCE)
# Ensure libSRTP resolves its own compatibility FindMbedTLS module. The newer
# libdatachannel module attempts to mutate imported targets and is intended for
# installed Mbed TLS packages rather than add_subdirectory() targets.
list(PREPEND CMAKE_MODULE_PATH "${LIBDATACHANNEL_ROOT}/deps/libsrtp/cmake")

# Keep libdatachannel's shared-library configuration enabled so its vendored
# dependency install rules stay disabled, but link only its explicit static
# target below. Excluding the shared target from ALL prevents datachannel.dll
# from being built or copied into the application directory.
set(BUILD_SHARED_LIBS ON CACHE BOOL "Configure libdatachannel shared target" FORCE)
set(BUILD_SHARED_DEPS_LIBS OFF CACHE BOOL "" FORCE)
set(USE_MBEDTLS ON CACHE BOOL "" FORCE)
set(USE_GNUTLS OFF CACHE BOOL "" FORCE)
set(USE_NICE OFF CACHE BOOL "" FORCE)
set(PREFER_SYSTEM_LIB OFF CACHE BOOL "" FORCE)
set(NO_MEDIA OFF CACHE BOOL "" FORCE)
set(NO_WEBSOCKET OFF CACHE BOOL "" FORCE)
set(NO_EXAMPLES ON CACHE BOOL "" FORCE)
set(NO_TESTS ON CACHE BOOL "" FORCE)
set(LIBSRTP_TEST_APPS OFF CACHE BOOL "" FORCE)
set(LIBSRTP_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
add_subdirectory("${LIBDATACHANNEL_ROOT}" third_party/libdatachannel EXCLUDE_FROM_ALL)
set_target_properties(datachannel PROPERTIES EXCLUDE_FROM_ALL TRUE)

set(REMOE_WEBRTC_TRANSPORT_SOURCES
    src/webrtc_tcp_bootstrap.cpp
    src/webrtc_tcp_bootstrap.h
    src/webrtc_transport.cpp
    src/weak_video.cpp
    src/webrtc_transport.h
    src/webrtc_websocket_signaling.cpp
    src/webrtc_websocket_signaling.h)

option(REMOE_ENABLE_PAIRED_DIRECT "Offer authenticated, native Windows direct sessions in the UI" ON)

function(add_remoe_webrtc_transport target enable_native_receiver)
    add_library(${target} STATIC ${REMOE_WEBRTC_TRANSPORT_SOURCES})
    target_include_directories(${target} PUBLIC src)
    if(REMOE_ENABLE_PAIRED_DIRECT)
        target_compile_definitions(${target} PUBLIC REMOE_ENABLE_PAIRED_DIRECT=1)
        target_sources(${target} PRIVATE src/direct_connection.cpp src/tcp_server.cpp)
        target_link_libraries(${target} PRIVATE mbedtls ws2_32)
    endif()
    target_compile_definitions(${target}
        PUBLIC REMOE_ENABLE_NATIVE_VIDEO_RECEIVER=${enable_native_receiver}
        PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _WIN32_WINNT=0x0A00)
    target_compile_options(${target} PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(${target}
        PUBLIC LibDataChannel::LibDataChannelStatic bcrypt crypt32 winmm)
endfunction()

# The shipping Host only answers browser/Android offers and sends encoded video.
# Keep the experimental C++ receive path out of that binary.
add_remoe_webrtc_transport(remoe_webrtc_transport 0)

set(_remoe_default_opus "${CMAKE_CURRENT_SOURCE_DIR}/third_party/opus-1.5.2")
if(EXISTS "${_remoe_default_opus}/CMakeLists.txt")
    set(_remoe_has_opus ON)
else()
    set(_remoe_default_opus "")
    set(_remoe_has_opus OFF)
endif()
option(REMOE_ENABLE_SYSTEM_AUDIO "Build opt-in Windows playback loopback support" ${_remoe_has_opus})
set(REMOE_OPUS_SOURCE_DIR "${_remoe_default_opus}" CACHE PATH "Path to Opus 1.5.2 sources")
if(REMOE_ENABLE_SYSTEM_AUDIO)
    if(REMOE_OPUS_SOURCE_DIR)
        if(NOT EXISTS "${REMOE_OPUS_SOURCE_DIR}/CMakeLists.txt" OR
           NOT EXISTS "${REMOE_OPUS_SOURCE_DIR}/include/opus.h")
            message(FATAL_ERROR "REMOE_OPUS_SOURCE_DIR must point to an existing Opus source tree")
        endif()
        function(remoe_add_local_opus)
            # Scope these settings to the dependency; do not disable remoe tests.
            set(BUILD_TESTING OFF)
            set(BUILD_SHARED_LIBS OFF)
            set(OPUS_BUILD_TESTING OFF)
            set(OPUS_BUILD_PROGRAMS OFF)
            set(OPUS_BUILD_SHARED_LIBRARY OFF)
            set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF)
            set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF)
            cmake_policy(SET CMP0077 NEW)
            add_subdirectory("${REMOE_OPUS_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/remoe-opus" EXCLUDE_FROM_ALL)
        endfunction()
        remoe_add_local_opus()
    else()
        find_package(Opus 1.5.2 CONFIG REQUIRED)
    endif()
    add_library(remoe_system_audio STATIC src/opus_audio.cpp src/windows_audio.cpp)
    target_include_directories(remoe_system_audio PUBLIC src)
    target_compile_definitions(remoe_system_audio PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_system_audio PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_system_audio PRIVATE Opus::opus ole32 uuid)
    if(EXISTS "${REMOE_OPUS_SOURCE_DIR}/COPYING")
        install(FILES "${REMOE_OPUS_SOURCE_DIR}/COPYING" DESTINATION licenses/opus)
    endif()
endif()

function(remoe_attach_native_files target)
    target_sources(${target} PRIVATE src/file_clipboard.cpp src/file_download.cpp)
    target_link_libraries(${target} PRIVATE comdlg32 advapi32 shell32 user32 ole32 wtsapi32)
endfunction()

function(remoe_attach_host_files target)
    remoe_attach_native_files(${target})
    target_sources(${target} PRIVATE src/native_file_session.cpp)
    target_link_libraries(${target} PRIVATE userenv)
endfunction()

function(remoe_attach_optional_system_audio target)
    if(REMOE_ENABLE_SYSTEM_AUDIO)
        target_compile_definitions(${target} PRIVATE REMOE_ENABLE_SYSTEM_AUDIO=1)
        target_link_libraries(${target} PRIVATE remoe_system_audio)
    endif()
endfunction()

# The oneVPL dispatcher is shared by the host encoder and optional native client
# decoder. If the vendored source is absent, the host remains buildable with its
# NVENC fallback.
set(VPL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libvpl"
    CACHE PATH "Path to Intel oneVPL source")
option(REMOE_BUILD_CLIENT "Build the experimental Intel oneVPL AV1 client" OFF)
option(REMOE_BUILD_X264_HOST "Build the GPL GDI/libyuv/x264 host" OFF)
option(REMOE_BUILD_GDI_HOST "Build the GDI/NVENC hardware encoding host" ON)
    option(REMOE_BUILD_NVDEC "Enable optional NVIDIA decoding in the Windows client" ON)

# Native-client and end-to-end transport tests still exercise the legacy C++
# receive path without adding it back to remoe_host.exe.
if(REMOE_BUILD_CLIENT OR BUILD_TESTING)
    add_remoe_webrtc_transport(remoe_webrtc_transport_with_receiver 1)
    if(REMOE_ENABLE_SYSTEM_AUDIO)
        target_compile_definitions(remoe_webrtc_transport_with_receiver PRIVATE REMOE_ENABLE_SYSTEM_AUDIO=1)
    endif()
endif()

if(EXISTS "${VPL_ROOT}/api/vpl/mfxvideo.h")
    # Build only the dispatcher. This avoids oneVPL's standalone packaging CMake,
    # which does not support every multi-config generator used by this project.
    add_library(remoe_vpl_dispatcher STATIC
        "${VPL_ROOT}/libvpl/src/windows/main.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_critical_section.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_dispatcher.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_dispatcher_log.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_driver_store_loader.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_dxva2_device.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_function_table.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_library_iterator.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_load_dll.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_win_reg_key.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_dispatcher_vpl.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_dispatcher_vpl_loader.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_dispatcher_vpl_config.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_dispatcher_vpl_lowlatency.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_dispatcher_vpl_log.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_dispatcher_vpl_msdk.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_config_interface/mfx_config_interface.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_config_interface/mfx_config_interface_string_api.cpp")
    target_include_directories(remoe_vpl_dispatcher
        PUBLIC "${VPL_ROOT}/api"
        PRIVATE "${VPL_ROOT}/libvpl")
    target_compile_definitions(remoe_vpl_dispatcher PRIVATE
        MFX_DEPRECATED_OFF
        ONEVPL_EXPERIMENTAL)
endif()

set(NVENC_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/NVENC_Video_Codec_SDK_13.0.37"
    CACHE PATH "Path to NVIDIA Video Codec SDK")
set(NVENC_INTERFACE_DIR "${NVENC_SDK_ROOT}/Interface")
set(NVENC_SAMPLE_DIR "${NVENC_SDK_ROOT}/Samples/NvCodec")

foreach(required_file
        "${NVENC_INTERFACE_DIR}/nvEncodeAPI.h"
        "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoder.h"
        "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoder.cpp"
        "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoderD3D11.cpp")
    if(NOT EXISTS "${required_file}")
        message(FATAL_ERROR "Missing NVENC SDK file: ${required_file}")
    endif()
endforeach()

include(cmake/PairedRecorder.cmake)

# All capture backends compile the same host loop and need these existing Windows helpers.
set(REMOE_HOST_WINDOWS_SOURCES
    src/host_setup.cpp
    src/host_setup.h
    src/host_setup.rc
    src/host_setup_model.h
    src/host_vdd_install.cpp
    src/secure_desktop.cpp
    src/secure_desktop.h
    # Snapshot/restore of display modes and the default audio endpoint around the RDP
    # unlock (tscon hands the session back at the wrong resolution / wrong speaker).
    # Needs ole32 (already linked) for the audio endpoint COM objects.
    src/desktop_environment.cpp
    src/desktop_environment.h
    src/input_desktop_thread.h
    # Hands an incoming RDP session back to the physical console while the PC is locked. Watches and
    # runs tscon only - it never starts an RDP connection (that is the client's half).
    src/auto_tscon.cpp
    src/auto_tscon.h
    src/vhid_keyboard.cpp
    src/vhid_keyboard.h
    src/injection_matrix.cpp
)

add_executable(remoe_host
    src/remoe.rc
    src/remoe_host.manifest
    src/clipboard.cpp
    src/clipboard.h
    src/clipboard_history.cpp
    src/clipboard_history.h
    src/host_identity.cpp
    src/host_identity.h
    src/main.cpp
    src/adaptive_stream_controller.cpp
    src/adaptive_stream_controller.h
    src/desktop_capture.cpp
    src/desktop_capture.h
    src/display_enum.cpp
    src/display_enum.h
    src/protocol.h
    ${REMOE_HOST_WINDOWS_SOURCES}
    src/video_encoder.cpp
    src/video_encoder.h
    src/windows_service.cpp
    src/windows_service.h
    src/virtual_display.cpp
    src/virtual_display.h
    src/nvenc_api_loader.cpp
    src/nvenc_encoder.cpp
    "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoder.cpp"
    "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoderD3D11.cpp")

if(TARGET remoe_vpl_dispatcher)
    target_sources(remoe_host PRIVATE src/vpl_encoder.cpp)
    target_compile_definitions(remoe_host PRIVATE
        REMOE_HAS_VPL_ENCODER=1
        ONEVPL_EXPERIMENTAL)
    target_link_libraries(remoe_host PRIVATE remoe_vpl_dispatcher)
else()
    message(WARNING "Intel oneVPL source not found at ${VPL_ROOT}; remoe_host will use NVENC only")
endif()

target_include_directories(remoe_host PRIVATE
    src
    "${NVENC_INTERFACE_DIR}"
    "${NVENC_SAMPLE_DIR}"
    "${NVENC_SDK_ROOT}/Samples/Utils")

target_compile_definitions(remoe_host PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    REMOE_VERSION="${PROJECT_VERSION}"
    _WIN32_WINNT=0x0A00)

target_compile_options(remoe_host PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)

target_link_options(remoe_host PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/MANIFESTUAC:NO>)

target_link_libraries(remoe_host PRIVATE
    remoe_webrtc_transport
    newdev winhttp bcrypt wintrust
    advapi32
    cfgmgr32
    # Machine-scope Host identity protection.
    crypt32
    d3d11
    dxgi
    hid
    # IMMDeviceEnumerator / IMMDevice for the audio-endpoint restore - desktop_environment.cpp.
    mmdevapi
    ole32
    oleaut32
    setupapi
    shell32
    userenv
    wtsapi32
    ws2_32)
remoe_attach_host_files(remoe_host)
target_compile_definitions(remoe_host PRIVATE REMOE_HOST_PANEL=1)
target_sources(remoe_host PRIVATE src/paired_host_panel.cpp src/physical_target.cpp src/physical_target.h)
target_link_libraries(remoe_host PRIVATE user32 gdi32 comctl32 bcrypt iphlpapi windowsapp)
remoe_attach_optional_system_audio(remoe_host)
install(TARGETS remoe_host RUNTIME DESTINATION bin)

if(REMOE_BUILD_X264_HOST)
    set(LIBYUV_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libyuv"
        CACHE PATH "Path to libyuv source")
    set(X264_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/x264"
        CACHE PATH "Path to x264 source")
    set(X264_BUILD_ROOT "${X264_ROOT}/build-msvc"
        CACHE PATH "Path to configured x264 MSVC build")
    set(X264_LIBRARY "${X264_BUILD_ROOT}/libx264.lib"
        CACHE FILEPATH "Path to the static x264 library")

    foreach(required_file
            "${LIBYUV_ROOT}/CMakeLists.txt"
            "${LIBYUV_ROOT}/include/libyuv.h"
            "${X264_ROOT}/x264.h"
            "${X264_BUILD_ROOT}/x264_config.h"
            "${X264_LIBRARY}")
        if(NOT EXISTS "${required_file}")
            message(FATAL_ERROR
                "Missing x264 host dependency file: ${required_file}. "
                "See README.md for the separate GPL build instructions.")
        endif()
    endforeach()

    set(UNIT_TEST OFF CACHE BOOL "Build libyuv unit tests" FORCE)
    set(CMAKE_DISABLE_FIND_PACKAGE_JPEG TRUE CACHE BOOL
        "The remoe x264 path does not use libyuv MJPEG conversion" FORCE)
    add_subdirectory("${LIBYUV_ROOT}" third_party/libyuv EXCLUDE_FROM_ALL)

    add_library(remoe_x264 STATIC IMPORTED GLOBAL)
    set_target_properties(remoe_x264 PROPERTIES
        IMPORTED_LOCATION "${X264_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${X264_ROOT};${X264_BUILD_ROOT}")

    add_executable(remoe_host_x264
        ${REMOE_HOST_WINDOWS_SOURCES}
        src/virtual_display.cpp
        src/remoe.rc
        src/remoe_host.manifest
        src/clipboard.cpp
        src/clipboard.h
        src/clipboard_history.cpp
        src/clipboard_history.h
        src/display_enum.cpp
        src/display_enum.h
        src/encoded_video_frame.h
        src/gdi_capture.cpp
        src/gdi_capture.h
        src/host_identity.cpp
        src/host_identity.h
        src/main.cpp
        src/adaptive_stream_controller.cpp
        src/adaptive_stream_controller.h
        src/protocol.h
        src/windows_service.cpp
        src/windows_service.h
        src/x264_encoder.cpp
        src/x264_encoder.h)
    target_include_directories(remoe_host_x264 PRIVATE
        src
        "${LIBYUV_ROOT}/include")
    target_compile_definitions(remoe_host_x264 PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        REMOE_VERSION="${PROJECT_VERSION}"
        REMOE_CPU_CAPTURE_HOST=1
        REMOE_X264_HOST=1
        _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_host_x264 PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_options(remoe_host_x264 PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/MANIFESTUAC:NO>)
    target_link_libraries(remoe_host_x264 PRIVATE
        remoe_webrtc_transport
        newdev winhttp bcrypt wintrust
        cfgmgr32 crypt32 dxgi hid mmdevapi setupapi
        yuv
        remoe_x264
        advapi32
        gdi32
        ole32
        oleaut32
        shell32
        user32
        userenv
        wtsapi32
        ws2_32)
    remoe_attach_host_files(remoe_host_x264)
    remoe_attach_optional_system_audio(remoe_host_x264)
    install(TARGETS remoe_host_x264 RUNTIME DESTINATION bin)
    install(FILES "${X264_ROOT}/COPYING" DESTINATION licenses/x264)
    install(FILES "${LIBYUV_ROOT}/LICENSE" DESTINATION licenses/libyuv)
endif()

if(REMOE_BUILD_GDI_HOST)
# GDI-capture variant of the AV1 host. Capture runs on the CPU, so it can encode
# any display the desktop exposes — including indirect/virtual monitors used for
# headless operation — because the NVIDIA NVENC session no longer has to share a
# DXGI adapter with the captured output. Only NVENC is used; each captured frame
# is uploaded from CPU memory into the encoder's ARGB input texture.
add_executable(remoe_host_gdi
    ${REMOE_HOST_WINDOWS_SOURCES}
    src/remoe.rc
    src/remoe_host.manifest
    src/clipboard.cpp
    src/clipboard.h
    src/clipboard_history.cpp
    src/clipboard_history.h
    src/display_enum.cpp
    src/display_enum.h
    src/encoded_video_frame.h
    src/gdi_capture.cpp
    src/gdi_capture.h
    src/host_identity.cpp
    src/host_identity.h
    src/main.cpp
    src/adaptive_stream_controller.cpp
    src/adaptive_stream_controller.h
    src/protocol.h
    src/windows_service.cpp
    src/windows_service.h
    src/virtual_display.cpp
    src/virtual_display.h
    src/cpu_av1_encoder.cpp
    src/cpu_av1_encoder.h
    src/nvenc_api_loader.cpp
    src/nvenc_encoder.cpp
    "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoder.cpp"
    "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoderD3D11.cpp")
target_include_directories(remoe_host_gdi PRIVATE
    src
    "${NVENC_INTERFACE_DIR}"
    "${NVENC_SAMPLE_DIR}"
    "${NVENC_SDK_ROOT}/Samples/Utils")
target_compile_definitions(remoe_host_gdi PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    REMOE_VERSION="${PROJECT_VERSION}"
    REMOE_CPU_CAPTURE_HOST=1
    REMOE_GDI_AV1_HOST=1
    _WIN32_WINNT=0x0A00)
target_compile_options(remoe_host_gdi PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
target_link_options(remoe_host_gdi PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/MANIFESTUAC:NO>)
target_link_libraries(remoe_host_gdi PRIVATE
    remoe_webrtc_transport
    newdev winhttp bcrypt wintrust
    cfgmgr32 crypt32 hid mmdevapi
    advapi32
    d3d11
    dxgi
    gdi32
    ole32
    oleaut32
    setupapi
    shell32
    user32
    userenv
    wtsapi32
    ws2_32)
remoe_attach_host_files(remoe_host_gdi)
remoe_attach_optional_system_audio(remoe_host_gdi)
install(TARGETS remoe_host_gdi RUNTIME DESTINATION bin)
endif()

if(REMOE_BUILD_CLIENT AND TARGET remoe_vpl_dispatcher)
    add_executable(remoe_client WIN32
        src/remoe.rc
        src/account_client.cpp
        src/account_client.h
        src/clipboard.cpp
        src/clipboard.h
        src/clipboard_history.cpp
        src/clipboard_history.h
        src/client_identity.cpp
        src/client_identity.h
        src/client_main.cpp
        src/client_options.cpp
        src/client_options.h
        src/frame_age.h
        src/http_client.cpp
        src/http_client.h
        src/launcher_window.cpp
        src/launcher_window.h
        src/mf_decoder.cpp
        src/mf_decoder.h
        src/nv_decoder.cpp
        src/nv_decoder.h
        src/protocol.h
        src/remoe_client.manifest
        src/video_chunk_assembler.h
        src/video_decoder.cpp
        src/video_decoder.h
        src/video_window.cpp
        src/video_window.h
        src/vpl_decoder.cpp
        src/vpl_decoder.h)

    target_include_directories(remoe_client PRIVATE src)
    target_compile_definitions(remoe_client PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
        _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_client PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)

    # ★ The NVIDIA NvDecoder backend needs the CUDA toolkit headers plus two import
    # libraries (cuda.lib for the context, nvcuvid.lib for the decoder API). Optional on
    # purpose: without them the client still builds and runs with oneVPL only, so a machine
    # with no CUDA toolkit remains a supported build.
    set(CUDA_ROOT "C:/Program Files/NVIDIA GPU Computing Toolkit/CUDA/v12.1"
        CACHE PATH "Path to the CUDA toolkit used by the native client's NvDecoder backend")
    if(REMOE_BUILD_NVDEC AND EXISTS "${CUDA_ROOT}/include/cuda.h")
        target_sources(remoe_client PRIVATE
            "${NVENC_SAMPLE_DIR}/NvDecoder/NvDecoder.cpp")
        target_include_directories(remoe_client PRIVATE
            "${CUDA_ROOT}/include"
            "${NVENC_SAMPLE_DIR}"
            "${NVENC_SDK_ROOT}/Samples/Utils")
        target_compile_definitions(remoe_client PRIVATE REMOE_HAS_NVDECODER=1)
        target_link_libraries(remoe_client PRIVATE
            "${CUDA_ROOT}/lib/x64/cuda.lib"
            "${NVENC_SDK_ROOT}/Lib/win/x64/nvcuvid.lib")
        # ★★ Delay-load — this is what makes ONE exe work on every machine.
        #
        # cuda.lib / nvcuvid.lib are import libraries: linking them the normal way writes
        # nvcuda.dll / nvcuvid.dll into the exe's ORDINARY import table, so Windows demands
        # them at LOAD time. On a machine with only an Intel adapter (i3-9100 / UHD 630) there
        # is no NVIDIA driver, so the process dies before main — --list-decoders prints
        # nothing, and the symptom is "double-click does nothing / cannot run on this PC".
        #
        # /DELAYLOAD moves both DLLs into the DELAY import table: the exe starts anywhere, and
        # they are loaded only when CUDA/NVDEC is actually called. nv_decoder.cpp then checks
        # they are loadable with an explicit LoadLibraryW BEFORE the first CUDA call, so a
        # machine without the NVIDIA driver gets an ordinary "backend unavailable" and the
        # factory falls through to oneVPL. That is exactly the shape the host has always had:
        # the host encodes with NVENC yet has neither nvcuda.dll nor nvEncodeAPI in its imports.
        #
        # ★ Do NOT instead try to convert the delay-load failure into an exception: the delay
        # load helper (`__delayLoadHelper2`) has its own `__try/__except`, so a C++ exception
        # thrown from a failure hook is claimed there and re-raised as SEH — which
        # `catch (const std::exception&)` cannot catch. That mistake cost a round on 2026-09-29:
        # the client started and immediately vanished on an Intel-only machine.
        #
        # Testable criterion: after this change the PE import table must NOT list nvcuda.dll
        # or nvcuvid.dll any more (they move to the delay-import directory).
        target_link_options(remoe_client PRIVATE
            "/DELAYLOAD:nvcuda.dll"
            "/DELAYLOAD:nvcuvid.dll")
        target_link_libraries(remoe_client PRIVATE delayimp)
        message(STATUS
            "remoe_client: NVIDIA NvDecoder backend enabled (CUDA: ${CUDA_ROOT}, delay-loaded)")
    else()
        message(WARNING "CUDA toolkit not found at ${CUDA_ROOT}; remoe_client will use oneVPL only")
    endif()

    target_link_libraries(remoe_client PRIVATE
        remoe_webrtc_transport_with_receiver
        remoe_vpl_dispatcher
        d3d11
        dxgi
        imm32
        shell32
        winhttp
        # ★ Media Foundation — the decoder backend that works where oneVPL does not (see
        # mf_decoder.h). mfplat has MFStartup/MFTEnumEx, mfuuid the format GUIDs, ole32 the
        # COM plumbing that MF sits on.
        mfplat
        mf
        mfuuid
        ole32)
    target_sources(remoe_client PRIVATE src/video_preferences.cpp)
    remoe_attach_native_files(remoe_client)
    remoe_attach_optional_system_audio(remoe_client)
    install(TARGETS remoe_client RUNTIME DESTINATION bin)
elseif(REMOE_BUILD_CLIENT)
    message(STATUS "Intel oneVPL source not found at ${VPL_ROOT}; skipping remoe_client")
endif()

if(BUILD_TESTING)
    function(paired_ui_test name file)
        add_executable(remoe_${name} tests/${file}.cpp)
        target_include_directories(remoe_${name} PRIVATE src)
        target_compile_options(remoe_${name} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
        target_compile_definitions(remoe_${name} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
        target_link_libraries(remoe_${name} PRIVATE ws2_32)
        add_test(NAME ${name} COMMAND remoe_${name})
        set_tests_properties(${name} PROPERTIES TIMEOUT 40)
    endfunction()
    paired_ui_test(client_video_mode_test client_video_mode_test)
    paired_ui_test(client_decoder_probe_test client_decoder_probe_test)
    # Independent upstream regression models that remain usable across both paths.
    paired_ui_test(video_yuv420 video_yuv420_test)
    paired_ui_test(stdio_log stdio_log_test)
    paired_ui_test(host_recovery host_recovery_test)
    paired_ui_test(service_session service_session_test)
    paired_ui_test(session_display session_display_test)
    paired_ui_test(input_desktop_thread input_desktop_thread_test)
    paired_ui_test(host_setup_test host_setup_test)
    paired_ui_test(isolated_worker isolated_worker_test)
    target_compile_definitions(remoe_input_desktop_thread PRIVATE UNICODE _UNICODE)
    target_link_libraries(remoe_input_desktop_thread PRIVATE user32)
    target_sources(remoe_isolated_worker PRIVATE src/isolated_worker.cpp)
    if(REMOE_ENABLE_PAIRED_DIRECT)
        paired_ui_test(video_recovery_transport video_recovery_transport_test)
        target_link_libraries(remoe_video_recovery_transport PRIVATE remoe_webrtc_transport_with_receiver)
    endif()
    if(REMOE_ENABLE_SYSTEM_AUDIO)
        paired_ui_test(opus_audio opus_audio_test)
        target_link_libraries(remoe_opus_audio PRIVATE remoe_system_audio Opus::opus)
        paired_ui_test(opus_optional_track opus_optional_track_test)
        target_link_libraries(remoe_opus_optional_track PRIVATE remoe_system_audio Opus::opus remoe_webrtc_transport_with_receiver)
        if(REMOE_ENABLE_PAIRED_DIRECT)
            paired_ui_test(opus_transport opus_transport_test)
            target_link_libraries(remoe_opus_transport PRIVATE remoe_system_audio Opus::opus remoe_webrtc_transport_with_receiver)
        endif()
    endif()

    target_sources(remoe_client_video_mode_test PRIVATE src/client_options.cpp)
    target_link_libraries(remoe_client_video_mode_test PRIVATE remoe_webrtc_transport_with_receiver)
    paired_ui_test(video_window_lifecycle_test video_window_lifecycle_test)
    target_compile_definitions(remoe_video_window_lifecycle_test PRIVATE UNICODE _UNICODE)
    target_sources(remoe_video_window_lifecycle_test PRIVATE src/video_window.cpp)
    target_link_libraries(remoe_video_window_lifecycle_test PRIVATE d3d11 dxgi imm32 user32 gdi32)
    paired_ui_test(weak_video_test weak_video_test)
    target_link_libraries(remoe_weak_video_test PRIVATE remoe_webrtc_transport_with_receiver)
    paired_ui_test(recorder_options_test recorder_options_test)
    paired_ui_test(file_clipboard_test file_clipboard_test)
    remoe_attach_native_files(remoe_file_clipboard_test)
    paired_ui_test(paired_host_panel_test paired_host_panel_test)
    paired_ui_test(physical_target_test physical_target_test)
    target_sources(remoe_physical_target_test PRIVATE src/physical_target.cpp src/display_enum.cpp)
    target_link_libraries(remoe_physical_target_test PRIVATE user32 dxgi)
    paired_ui_test(clipboard_privacy_test clipboard_privacy_test)
    paired_ui_test(paired_client_wire_test paired_client_wire_test)
    paired_ui_test(paired_display_policy_test paired_display_policy_test)
    paired_ui_test(paired_encoder_recovery_test paired_encoder_recovery_test)
    paired_ui_test(paired_native_session_test paired_native_session_test)
    target_sources(remoe_paired_native_session_test PRIVATE src/clipboard.cpp src/clipboard_history.cpp)
    target_link_libraries(remoe_paired_native_session_test PRIVATE remoe_webrtc_transport_with_receiver)
    remoe_attach_optional_system_audio(remoe_paired_native_session_test)
    set_tests_properties(paired_native_session_test PROPERTIES TIMEOUT 65)
    paired_ui_test(paired_audio_receive_test paired_audio_receive_test)
    target_link_libraries(remoe_paired_audio_receive_test PRIVATE LibDataChannel::LibDataChannelStatic)
    if(REMOE_ENABLE_SYSTEM_AUDIO)
        paired_ui_test(paired_audio_playback_test paired_audio_playback_test)
        target_link_libraries(remoe_paired_audio_playback_test PRIVATE remoe_system_audio Opus::opus)
    endif()
    paired_ui_test(video_preferences_test video_preferences_test)
    target_sources(remoe_video_preferences_test PRIVATE src/video_preferences.cpp)
    target_link_libraries(remoe_video_preferences_test PRIVATE shell32 ole32 uuid)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixtures/preferences")
    set_tests_properties(video_preferences_test PROPERTIES
        ENVIRONMENT "TMP=${CMAKE_CURRENT_BINARY_DIR}/fixtures/preferences;TEMP=${CMAKE_CURRENT_BINARY_DIR}/fixtures/preferences")
    if(REMOE_ENABLE_PAIRED_DIRECT)
        paired_ui_test(direct_client_panel_test direct_client_panel_test)
        paired_ui_test(direct_connection_smoke direct_connection_smoke)
        target_link_libraries(remoe_direct_client_panel_test PRIVATE remoe_webrtc_transport_with_receiver)
        target_link_libraries(remoe_direct_connection_smoke PRIVATE remoe_webrtc_transport_with_receiver)
    endif()

    add_executable(remoe_frame_age_test
        tests/frame_age_test.cpp)
    target_include_directories(remoe_frame_age_test PRIVATE src)
    target_compile_options(remoe_frame_age_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME frame_age COMMAND remoe_frame_age_test)

    add_executable(remoe_video_chunk_assembler_test
        tests/video_chunk_assembler_test.cpp)
    target_include_directories(remoe_video_chunk_assembler_test PRIVATE src)
    target_compile_options(remoe_video_chunk_assembler_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME video_chunk_assembler COMMAND remoe_video_chunk_assembler_test)

    # Codec negotiation is pure logic (intersection + preference order), so it is testable without a
    # GPU, a driver or a socket — the same reason the assembler test above exists. Both ends must
    # agree on the rule, hence a test rather than a comment.
    add_executable(remoe_codec_negotiation_test
        tests/codec_negotiation_test.cpp)
    target_include_directories(remoe_codec_negotiation_test PRIVATE src)
    target_compile_options(remoe_codec_negotiation_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME codec_negotiation COMMAND remoe_codec_negotiation_test)

    # The clipboard-history panel promises "last 50 clips, at most 10 MB". Those are retention
    # rules with edge cases (duplicates, byte accounting, one oversized clip), and they are pure
    # logic, so they are pinned here rather than checked by copying text by hand.
    add_executable(remoe_clipboard_history_test
        tests/clipboard_history_test.cpp
        src/clipboard_history.cpp
        src/clipboard_history.h)
    target_include_directories(remoe_clipboard_history_test PRIVATE src)
    target_compile_options(remoe_clipboard_history_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME clipboard_history COMMAND remoe_clipboard_history_test)

    # The normalized edit must preserve backspace-only input before desktop dispatch.
    add_executable(remoe_text_input_drain_test
        tests/text_input_drain_test.cpp)
    target_include_directories(remoe_text_input_drain_test PRIVATE src)
    target_compile_options(remoe_text_input_drain_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME text_input_drain COMMAND remoe_text_input_drain_test)

    add_executable(remoe_paired_control_loopback tests/paired_control_loopback.cpp)
    target_include_directories(remoe_paired_control_loopback PRIVATE src)
    target_compile_definitions(remoe_paired_control_loopback PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    target_link_libraries(remoe_paired_control_loopback PRIVATE remoe_webrtc_transport)
    add_test(NAME paired_control_loopback COMMAND remoe_paired_control_loopback)
    set_tests_properties(paired_control_loopback PROPERTIES TIMEOUT 45)

    add_executable(remoe_paired_wire tests/paired_wire_test.cpp)
    target_include_directories(remoe_paired_wire PRIVATE src)
    target_compile_definitions(remoe_paired_wire PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    add_test(NAME paired_wire COMMAND remoe_paired_wire)

    add_executable(remoe_paired_text tests/paired_text_test.cpp)
    target_include_directories(remoe_paired_text PRIVATE src)
    target_compile_definitions(remoe_paired_text PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    add_test(NAME paired_text COMMAND remoe_paired_text)

    add_executable(remoe_paired_resolution tests/paired_resolution_contract.cpp)
    target_include_directories(remoe_paired_resolution PRIVATE src)
    target_compile_definitions(remoe_paired_resolution PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    add_test(NAME paired_resolution COMMAND remoe_paired_resolution)

    add_executable(remoe_system_audio_negotiation_test tests/system_audio_negotiation_test.cpp)
    target_include_directories(remoe_system_audio_negotiation_test PRIVATE src)
    add_test(NAME system_audio_negotiation COMMAND remoe_system_audio_negotiation_test)
    if(REMOE_ENABLE_SYSTEM_AUDIO)
        add_executable(remoe_system_audio_encoder_test tests/system_audio_encoder_test.cpp)
        target_link_libraries(remoe_system_audio_encoder_test PRIVATE remoe_system_audio Opus::opus)
        add_test(NAME system_audio_encoder COMMAND remoe_system_audio_encoder_test)
        add_executable(remoe_paired_audio_loopback tests/paired_audio_loopback.cpp)
        target_compile_definitions(remoe_paired_audio_loopback PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
        target_link_libraries(remoe_paired_audio_loopback PRIVATE remoe_webrtc_transport remoe_system_audio)
        add_test(NAME paired_audio_loopback COMMAND remoe_paired_audio_loopback)
        set_tests_properties(paired_audio_loopback PROPERTIES TIMEOUT 45)
    endif()

    # Covers the decision layer of SecureDesktop: which desktops count as secure, and
    # that a desktop switch is decided by NAME (two OpenInputDesktop calls on the same
    # desktop return different handles, so comparing handles would re-attach every
    # frame). No lock screen is needed and nothing is opened for the pure checks; the
    # live queries at the end report what this machine currently says.
    add_executable(remoe_secure_desktop_test
        tests/secure_desktop_test.cpp
        src/secure_desktop.cpp
        src/secure_desktop.h)
    target_include_directories(remoe_secure_desktop_test PRIVATE src)
    target_compile_options(remoe_secure_desktop_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_secure_desktop_test PRIVATE user32)
    add_test(NAME secure_desktop COMMAND remoe_secure_desktop_test)



    foreach(case_name av1_rtp_recovery video_recovery_watchdog presentation_gate)
        add_executable(remoe_${case_name}_test tests/${case_name}_test.cpp)
        target_include_directories(remoe_${case_name}_test PRIVATE src)
        target_compile_options(remoe_${case_name}_test PRIVATE
            $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
        add_test(NAME ${case_name} COMMAND remoe_${case_name}_test)
    endforeach()
    target_link_libraries(remoe_av1_rtp_recovery_test PRIVATE remoe_webrtc_transport_with_receiver)

    add_executable(remoe_adaptive_stream_controller_test
        tests/adaptive_stream_controller_test.cpp
        src/adaptive_stream_controller.cpp
        src/adaptive_stream_controller.h)
    target_include_directories(remoe_adaptive_stream_controller_test PRIVATE src)
    target_compile_options(remoe_adaptive_stream_controller_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME adaptive_stream_controller COMMAND remoe_adaptive_stream_controller_test)

    add_executable(remoe_pending_decision_test
        tests/adaptive_stream_controller_pending_decision.cpp src/adaptive_stream_controller.cpp)
    target_include_directories(remoe_pending_decision_test PRIVATE src)
    add_test(NAME pending_decision COMMAND remoe_pending_decision_test)

    # Uses a fake COM object; unlike the capture contract test, no live desktop is acquired.
    add_executable(remoe_frame_release_test tests/desktop_capture_frame_release.cpp)
    target_include_directories(remoe_frame_release_test PRIVATE src)
    target_link_libraries(remoe_frame_release_test PRIVATE d3d11 dxgi user32 gdi32 windowsapp)
    add_test(NAME frame_release COMMAND remoe_frame_release_test)

    # Guards the --manage-vdd decision itself. Pure logic (no desktop, no
    # setupapi link needed beyond what virtual_display.cpp already pulls in),
    # which matters because the case it exists for - a monitor switched off
    # with its cable still plugged in - cannot be reproduced on demand.
    add_executable(remoe_virtual_display_decision_test
        tests/virtual_display_decision_test.cpp
        src/virtual_display.cpp
        src/virtual_display.h
        src/display_enum.cpp
        src/display_enum.h)
    target_include_directories(remoe_virtual_display_decision_test PRIVATE src)
    target_compile_options(remoe_virtual_display_decision_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_virtual_display_decision_test PRIVATE setupapi cfgmgr32 dxgi user32)
    add_test(NAME virtual_display_decision COMMAND remoe_virtual_display_decision_test)

    # Guards the capture-recovery contract in the session loop: acquire() must
    # throw (not silently return false) when the capture is invalidated, so the
    # recovery block has something to catch, and a rebuilt capture must work and
    # keep the cursor-compositing setting. Needs a desktop, so it is not part of
    # the pure-logic tests above.
    add_executable(remoe_capture_failure_contract_test
        tests/capture_failure_contract.cpp
        src/display_enum.cpp
        src/display_enum.h
        src/gdi_capture.cpp
        src/gdi_capture.h)
    target_include_directories(remoe_capture_failure_contract_test PRIVATE src)
    target_compile_options(remoe_capture_failure_contract_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_capture_failure_contract_test PRIVATE user32 gdi32 dxgi)
    add_test(NAME capture_failure_contract COMMAND remoe_capture_failure_contract_test)
    set_tests_properties(capture_failure_contract PROPERTIES TIMEOUT 30)

    # Guards the same recovery contract for the Desktop Duplication host: a
    # recreate failure (the shape a display switch leaves behind) must return
    # false, not throw, so the shared capture-recovery block can back off and
    # rebuild instead of aborting the session.
    add_executable(remoe_dd_capture_failure_contract_test
        tests/dd_capture_failure_contract.cpp
        src/desktop_capture.cpp
        src/desktop_capture.h)
    target_include_directories(remoe_dd_capture_failure_contract_test PRIVATE src)
    target_compile_options(remoe_dd_capture_failure_contract_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_dd_capture_failure_contract_test PRIVATE d3d11 dxgi windowsapp)
    add_test(NAME dd_capture_failure_contract COMMAND remoe_dd_capture_failure_contract_test)
set_tests_properties(dd_capture_failure_contract PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)

    add_executable(remoe_nvenc_hdr10_smoke
        tests/nvenc_hdr10_smoke.cpp
        src/nvenc_encoder.cpp src/nvenc_api_loader.cpp
        "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoder.cpp"
        "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoderD3D11.cpp")
    target_include_directories(remoe_nvenc_hdr10_smoke PRIVATE src
        "${NVENC_INTERFACE_DIR}" "${NVENC_SAMPLE_DIR}" "${NVENC_SDK_ROOT}/Samples/Utils")
    target_compile_definitions(remoe_nvenc_hdr10_smoke PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(remoe_nvenc_hdr10_smoke PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/EHsc /utf-8>)
    target_link_libraries(remoe_nvenc_hdr10_smoke PRIVATE d3d11 dxgi)
    add_test(NAME nvenc_hdr10_smoke COMMAND remoe_nvenc_hdr10_smoke)
    set_tests_properties(nvenc_hdr10_smoke PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)

    if(REMOE_BUILD_X264_HOST)
        add_executable(remoe_x264_encoder_smoke
            tests/x264_encoder_smoke.cpp
            src/x264_encoder.cpp
            src/x264_encoder.h
            src/encoded_video_frame.h)
        target_include_directories(remoe_x264_encoder_smoke PRIVATE
            src
            "${LIBYUV_ROOT}/include")
        target_compile_options(remoe_x264_encoder_smoke PRIVATE
            $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
        target_link_libraries(remoe_x264_encoder_smoke PRIVATE yuv remoe_x264)
        add_test(NAME x264_encoder_smoke COMMAND remoe_x264_encoder_smoke)
        set_tests_properties(x264_encoder_smoke PROPERTIES TIMEOUT 30)
    endif()

    add_executable(remoe_webrtc_transport_smoke
        tests/webrtc_transport_smoke.cpp)
    target_compile_definitions(remoe_webrtc_transport_smoke PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_webrtc_transport_smoke PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_webrtc_transport_smoke PRIVATE
        remoe_webrtc_transport_with_receiver)
    add_test(NAME webrtc_transport_smoke COMMAND remoe_webrtc_transport_smoke)
    set_tests_properties(webrtc_transport_smoke PROPERTIES TIMEOUT 30)

    add_executable(remoe_webrtc_tcp_bootstrap_smoke
        tests/webrtc_tcp_bootstrap_smoke.cpp)
    target_compile_definitions(remoe_webrtc_tcp_bootstrap_smoke PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_webrtc_tcp_bootstrap_smoke PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_webrtc_tcp_bootstrap_smoke PRIVATE
        remoe_webrtc_transport_with_receiver)
    add_test(NAME webrtc_tcp_bootstrap_smoke COMMAND remoe_webrtc_tcp_bootstrap_smoke)
    set_tests_properties(webrtc_tcp_bootstrap_smoke PROPERTIES TIMEOUT 30)

    add_executable(remoe_webrtc_websocket_signaling_smoke
        tests/webrtc_websocket_signaling_smoke.cpp)
    target_compile_definitions(remoe_webrtc_websocket_signaling_smoke PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_webrtc_websocket_signaling_smoke PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_webrtc_websocket_signaling_smoke PRIVATE
        remoe_webrtc_transport_with_receiver)
endif()
