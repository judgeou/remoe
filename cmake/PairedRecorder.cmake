# Standalone AV1 recorder; FFmpeg only remuxes the encoded stream into MP4.
add_executable(remoe_recorder WIN32
    "${CMAKE_CURRENT_LIST_DIR}/../src/recorder_main.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/desktop_capture.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/display_enum.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/remoe.rc"
    "${CMAKE_CURRENT_LIST_DIR}/../src/video_encoder.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/nvenc_api_loader.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/nvenc_encoder.cpp"
    "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoder.cpp"
    "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoderD3D11.cpp")
target_include_directories(remoe_recorder PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../src" "${NVENC_INTERFACE_DIR}"
    "${NVENC_SAMPLE_DIR}" "${NVENC_SDK_ROOT}/Samples/Utils")
if(TARGET remoe_vpl_dispatcher)
    target_sources(remoe_recorder PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../src/vpl_encoder.cpp")
    target_compile_definitions(remoe_recorder PRIVATE REMOE_HAS_VPL_ENCODER=1 ONEVPL_EXPERIMENTAL)
    target_link_libraries(remoe_recorder PRIVATE remoe_vpl_dispatcher)
endif()
target_compile_definitions(remoe_recorder PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(remoe_recorder PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
target_link_libraries(remoe_recorder PRIVATE d3d11 dxgi ole32 shell32 user32 gdi32 winmm windowsapp)
install(TARGETS remoe_recorder RUNTIME DESTINATION bin)
