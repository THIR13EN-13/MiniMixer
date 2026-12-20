cmake_minimum_required(VERSION 3.22)

# ==============================================================================
# 0. 版本号 —— 全局唯一来源
# 程序的所有版本信息（Windows PE 文件版本、ProjectInfo::versionString /
# versionNumber、About 窗口）均由这里派生，发布新版本时
# 只需修改本段。
# ==============================================================================
set(MINIMIXER_VERSION_MAJOR 0)     # x 位
set(MINIMIXER_VERSION_MINOR 1)     # y 位
set(MINIMIXER_VERSION_PATCH 8)     # z 位
set(MINIMIXER_VERSION "${MINIMIXER_VERSION_MAJOR}.${MINIMIXER_VERSION_MINOR}.${MINIMIXER_VERSION_PATCH}")
set(MINIMIXER_DISPLAY_VERSION "${MINIMIXER_VERSION} Release")   # UI / About 展示用

project(MiniMixer
    VERSION ${MINIMIXER_VERSION}
    DESCRIPTION "轻量级单通道独立音频混音台"
    LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ==============================================================================
# 1. 定位 JUCE
# ==============================================================================
# 优先级：
#   1. CMake 命令行参数 -D JUCE_DIR=<path>
#   2. 环境变量 JUCE_DIR
#   3. 项目根目录附近的常见位置（../JUCE、../../JUCE 等）
#
# 设置后即可直接使用本 CMake 配置构建，不依赖 Projucer 导出的 IDE 工程。
if(NOT DEFINED JUCE_DIR)
    if(DEFINED ENV{JUCE_DIR})
        file(TO_CMAKE_PATH "$ENV{JUCE_DIR}" JUCE_DIR)
    endif()
endif()

if(NOT JUCE_DIR)
    # ProgramFiles(x86) 环境变量名包含括号，无法直接用 $ENV{...} 读取，
    # 这里通过 cmd 获取，避免 CMake 解析错误。
    if(WIN32)
        execute_process(
            COMMAND cmd /c "echo %ProgramFiles(x86)%"
            OUTPUT_VARIABLE _program_files_x86
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
    endif()

    set(_juce_candidates
        "${CMAKE_CURRENT_SOURCE_DIR}/../JUCE"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../JUCE"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../JUCE"
        "$ENV{USERPROFILE}/JUCE"
        "$ENV{USERPROFILE}/source/JUCE"
        "$ENV{USERPROFILE}/source/repos/JUCE"
        "$ENV{ProgramFiles}/JUCE"
        "${_program_files_x86}/JUCE"
        "C:/JUCE"
        "D:/JUCE")

    foreach(_candidate IN LISTS _juce_candidates)
        if(EXISTS "${_candidate}/CMakeLists.txt")
            set(JUCE_DIR "${_candidate}")
            break()
        endif()
    endforeach()
endif()

if(NOT JUCE_DIR OR NOT EXISTS "${JUCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
        "找不到 JUCE 根目录。请通过以下任一方式指定：\n"
        "  1. 设置环境变量 JUCE_DIR=<JUCE 根目录>\n"
        "  2. 配置时传入 -D JUCE_DIR=<JUCE 根目录>\n"
        "  3. 将 JUCE 放在项目根目录的 ../JUCE、../../JUCE 等常见位置。")
endif()

message(STATUS "MiniMixer: 使用 JUCE 目录: ${JUCE_DIR}")
add_subdirectory("${JUCE_DIR}" JUCE)

# ==============================================================================
# 1.5 ASIO 支持
# ==============================================================================
# 本项目使用 Steinberg ASIO SDK 提供 ASIO 音频设备支持。
# 使用 ASIO SDK 即表示你同意 Steinberg 的许可协议：
#   https://www.steinberg.net/en/company/developers.html
# ASIO 是 Steinberg Media Technologies GmbH 的注册商标。
if(NOT DEFINED ASIO_DIR)
    if(DEFINED ENV{ASIO_DIR})
        file(TO_CMAKE_PATH "$ENV{ASIO_DIR}" ASIO_DIR)
    endif()
endif()

if(NOT ASIO_DIR)
    set(_asio_candidates
        "${CMAKE_CURRENT_SOURCE_DIR}/../SDK/asiosdk_2.3.3_2019-06-14"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../SDK/asiosdk_2.3.3_2019-06-14"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../SDK/asiosdk_2.3.3_2019-06-14"
        "$ENV{USERPROFILE}/SDK/asiosdk_2.3.3_2019-06-14"
        "C:/SDK/asiosdk_2.3.3_2019-06-14"
        "D:/CodePacks/Store/SDK/asiosdk_2.3.3_2019-06-14")

    foreach(_candidate IN LISTS _asio_candidates)
        if(EXISTS "${_candidate}/common/iasiodrv.h")
            set(ASIO_DIR "${_candidate}")
            break()
        endif()
    endforeach()
endif()

if(NOT ASIO_DIR OR NOT EXISTS "${ASIO_DIR}/common/iasiodrv.h")
    message(FATAL_ERROR
        "找不到 Steinberg ASIO SDK。请通过以下任一方式指定：\n"
        "  1. 设置环境变量 ASIO_DIR=<ASIO SDK 根目录>\n"
        "  2. 配置时传入 -D ASIO_DIR=<ASIO SDK 根目录>\n"
        "  3. 将 ASIO SDK 放在常见位置（如 ../SDK/asiosdk_2.3.3_2019-06-14）。")
endif()

message(STATUS "MiniMixer: 使用 ASIO SDK 目录: ${ASIO_DIR}")
set(_asio_include_dir "${ASIO_DIR}/common")

# ==============================================================================
# 2. 源文件
# ==============================================================================
set(_minixer_sources
    Source/Main.cpp
    Source/MainComponent.cpp
    Source/MainComponent.h
    Source/Mixer/MixerTrack.h
    Source/LookAndFeel/MixerLookAndFeel.cpp
    Source/LookAndFeel/MixerLookAndFeel.h
    Source/Plugin/PluginRegistry.cpp
    Source/Plugin/PluginRegistry.h
    Source/Plugin/PluginManagerComponent.cpp
    Source/Plugin/PluginManagerComponent.h
    Source/Plugin/PluginEditorWindow.cpp
    Source/Plugin/PluginEditorWindow.h
    Source/Plugin/PluginArchitecture.cpp
    Source/Plugin/PluginArchitecture.h
    Source/Plugin/PluginNode.h
    Source/Plugin/LocalPluginNode.cpp
    Source/Plugin/LocalPluginNode.h
    Source/Plugin/PluginBlacklist.cpp
    Source/Plugin/PluginBlacklist.h
    Source/Plugin/PluginSlotState.h
    Source/Plugin/StudioOneImporter.cpp
    Source/Plugin/StudioOneImporter.h
    Source/Plugin/PluginSelectorComponent.cpp
    Source/Plugin/PluginSelectorComponent.h
    Source/PluginScanner/ScannerData.h
    Source/PluginScanner/VST3Scanner.h
    Source/PluginScanner/VST3Scanner.cpp
    Source/PluginScanner/VST3PluginDescriptionMapper.h
    Source/Settings/AppSettings.cpp
    Source/Settings/AppSettings.h
    Source/Settings/VirtualAudioDriver.cpp
    Source/Settings/VirtualAudioDriver.h
    Source/Settings/KeyboardShortcut.cpp
    Source/Settings/KeyboardShortcut.h
    Source/Settings/ShortcutInputSource.cpp
    Source/Settings/ShortcutInputSource.h
    Source/Settings/MidiShortcutInputManager.cpp
    Source/Settings/MidiShortcutInputManager.h
    Source/Settings/HidShortcutInputManager.cpp
    Source/Settings/HidShortcutInputManager.h
    Source/Components/LevelMeterComponent.cpp
    Source/Components/LevelMeterComponent.h
    Source/Components/PrecisionDragSlider.cpp
    Source/Components/PrecisionDragSlider.h
    Source/Components/FaderComponent.cpp
    Source/Components/FaderComponent.h
    Source/Components/PluginSlotComponent.cpp
    Source/Components/PluginSlotComponent.h
    Source/Components/ChannelStripComponent.cpp
    Source/Components/ChannelStripComponent.h
    Source/Components/SettingsComponent.cpp
    Source/Components/SettingsComponent.h
    Source/Components/PresetBarComponent.cpp
    Source/Components/PresetBarComponent.h
    Source/Components/LevelMeterProcessor.cpp
    Source/Components/LevelMeterProcessor.h
    Source/Components/PluginMonitorWindow.cpp
    Source/Components/PluginMonitorWindow.h
    Source/Components/KeyCaptureButton.cpp
    Source/Components/KeyCaptureButton.h
    Source/Components/ShortcutsSettingsComponent.cpp
    Source/Components/ShortcutsSettingsComponent.h
    Source/Components/SlideToConfirmComponent.cpp
    Source/Components/SlideToConfirmComponent.h
    Source/Components/AboutComponent.cpp
    Source/Components/AboutComponent.h
    Source/Components/SendRackComponent.cpp
    Source/Components/SendRackComponent.h
    Source/Components/TrackAdministration.h
    Source/Components/TracksSettingsComponent.cpp
    Source/Components/TracksSettingsComponent.h
    Source/Components/RecordingPanelComponent.cpp
    Source/Components/RecordingPanelComponent.h
    Source/Components/RecordingWaveformComponent.cpp
    Source/Components/RecordingWaveformComponent.h
    Source/Recording/RecordTapProcessor.cpp
    Source/Recording/RecordTapProcessor.h
    Source/Recording/PlaybackProcessor.cpp
    Source/Recording/PlaybackProcessor.h
    Source/Bluetooth/BluetoothAudioManager.cpp
    Source/Bluetooth/BluetoothAudioManager.h
    Source/Bluetooth/BluetoothLoopbackProcessor.cpp
    Source/Bluetooth/BluetoothLoopbackProcessor.h
    Source/AsioVadPro/AsioVadPro.cpp
    Source/AsioVadPro/AsioVadPro.h
)

# Release 保持 /O2 实时处理性能，只裁剪未引用代码并合并相同函数。
function(minimixer_optimize_release target)
    if(MSVC)
        target_compile_options(${target} PRIVATE
            $<$<CONFIG:Release>:/Gy>
            $<$<CONFIG:Release>:/Gw>
            $<$<CONFIG:Release>:/GL>)
        target_link_options(${target} PRIVATE
            $<$<CONFIG:Release>:/OPT:REF>
            $<$<CONFIG:Release>:/OPT:ICF>
            $<$<CONFIG:Release>:/LTCG>)
    endif()
endfunction()

# ==============================================================================
# 2.5 随附 VST3：Tone Generator、Limiter & Compressor
# ==============================================================================
# ==============================================================================
# 2.5 随附 VST3：Tone Generator、Limiter & Compressor
#     两者均为原生实现（VST3 SDK + Win32/GDI+），不链接任何 JUCE 模块。
# ==============================================================================
if(WIN32)
    set(_vst3_sdk_dir "${JUCE_DIR}/modules/juce_audio_processors_headless/format_types/VST3_SDK")

    set(_vst3_sdk_sources
        "${_vst3_sdk_dir}/base/source/baseiids.cpp"
        "${_vst3_sdk_dir}/base/source/fbuffer.cpp"
        "${_vst3_sdk_dir}/base/source/fdebug.cpp"
        "${_vst3_sdk_dir}/base/source/fobject.cpp"
        "${_vst3_sdk_dir}/base/source/fstreamer.cpp"
        "${_vst3_sdk_dir}/base/source/fstring.cpp"
        "${_vst3_sdk_dir}/base/source/updatehandler.cpp"
        "${_vst3_sdk_dir}/base/thread/source/flock.cpp"
        "${_vst3_sdk_dir}/pluginterfaces/base/conststringtable.cpp"
        "${_vst3_sdk_dir}/pluginterfaces/base/coreiids.cpp"
        "${_vst3_sdk_dir}/pluginterfaces/base/funknown.cpp"
        "${_vst3_sdk_dir}/pluginterfaces/base/ustring.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/common/commonstringconvert.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/common/memorystream.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/common/pluginview.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/utility/stringconvert.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/vstbus.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/vstcomponent.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/vstcomponentbase.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/vsteditcontroller.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/vstinitiids.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/vstparameters.cpp")

    function(minimixer_add_native_vst3 target output_name)
        add_library(${target} MODULE ${ARGN} ${_vst3_sdk_sources})

        set_target_properties(${target} PROPERTIES
            OUTPUT_NAME "${output_name}"
            PREFIX ""
            SUFFIX ".vst3")

        target_include_directories(${target} PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/Source"
            "${_vst3_sdk_dir}")

        target_compile_definitions(${target} PRIVATE
            _CRT_SECURE_NO_WARNINGS
            UNICODE
            _UNICODE
            NOMINMAX)

        if(MSVC)
            target_compile_options(${target} PRIVATE /utf-8 /W3)
        endif()

        minimixer_optimize_release(${target})
        target_link_libraries(${target} PRIVATE gdiplus ole32 user32 gdi32)
    endfunction()

    minimixer_add_native_vst3(ToneGeneratorNative "Tone Generator"
        Source/Plugin/ToneGenerator/Native/ToneGeneratorNative.cpp
        Source/Plugin/ToneGenerator/Native/ToneGeneratorNative.h
        Source/Plugin/ToneGenerator/Native/ToneGeneratorView.cpp
        Source/Plugin/ToneGenerator/Native/ToneGeneratorView.h)

    minimixer_add_native_vst3(LimiterNative "LimiterCompressor"
        Source/Plugin/Limiter/Native/LimiterNative.cpp
        Source/Plugin/Limiter/Native/LimiterNative.h
        Source/Plugin/Limiter/Native/LimiterView.cpp
        Source/Plugin/Limiter/Native/LimiterView.h)

    # 全新 1176 FET Limiter：独立 Rev D 降阶白盒模型，不随 MiniMixer 主程序构建。
    minimixer_add_native_vst3(FET1176Native "Mini 76 FET"
        Source/Plugin/FET1176/Native/RevDNetwork.cpp
        Source/Plugin/FET1176/Native/RevDNetwork.h
        Source/Plugin/FET1176/Native/Fet1176Dsp.cpp
        Source/Plugin/FET1176/Native/Fet1176Dsp.h
        Source/Plugin/FET1176/Native/Fet1176Native.cpp
        Source/Plugin/FET1176/Native/Fet1176Native.h
        Source/Plugin/FET1176/Native/Fet1176View.cpp
        Source/Plugin/FET1176/Native/Fet1176View.h)
    set_target_properties(FET1176Native PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/release"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/release")
    foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
        string(TOUPPER "${config}" config_upper)
        set_target_properties(FET1176Native PROPERTIES
            "RUNTIME_OUTPUT_DIRECTORY_${config_upper}" "${CMAKE_CURRENT_SOURCE_DIR}/release"
            "LIBRARY_OUTPUT_DIRECTORY_${config_upper}" "${CMAKE_CURRENT_SOURCE_DIR}/release")
    endforeach()

    minimixer_add_native_vst3(Preamp610ANative "Mini 610 A"
        Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h
        Source/Plugin/Preamp610A/Native/Preamp610ADsp.cpp
        Source/Plugin/Preamp610A/Native/Preamp610ADsp.h
        Source/Plugin/Preamp610A/Native/Preamp610ANative.cpp
        Source/Plugin/Preamp610A/Native/Preamp610ANative.h
        Source/Plugin/Preamp610A/Native/Preamp610AView.cpp
        Source/Plugin/Preamp610A/Native/Preamp610AView.h)
    set_target_properties(Preamp610ANative PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/release"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/release")
    foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
        string(TOUPPER "${config}" config_upper)
        set_target_properties(Preamp610ANative PROPERTIES
            "RUNTIME_OUTPUT_DIRECTORY_${config_upper}" "${CMAKE_BINARY_DIR}/Release"
            "LIBRARY_OUTPUT_DIRECTORY_${config_upper}" "${CMAKE_BINARY_DIR}/Release")
    endforeach()
    add_custom_command(TARGET Preamp610ANative POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/release/Mini 610 A.vst3/Contents/x86_64-win"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:Preamp610ANative>"
            "${CMAKE_CURRENT_SOURCE_DIR}/release/Mini 610 A.vst3/Contents/x86_64-win/Mini 610 A.vst3"
        COMMENT "Packaging Mini 610 A.vst3")

    option(MINIMIXER_BUILD_PREAMP610A_TESTS "Build standalone 610-A tests and black-box measurement tools" OFF)
    if(MINIMIXER_BUILD_PREAMP610A_TESTS)
        add_executable(Preamp610ATests
            Source/Plugin/Preamp610A/Tests/Preamp610ATests.cpp
            Source/Plugin/Preamp610A/Native/Preamp610ADsp.cpp
            Source/Plugin/Preamp610A/Native/Preamp610ADsp.h
            Source/Plugin/Preamp610A/Native/Preamp610ANative.cpp
            Source/Plugin/Preamp610A/Native/Preamp610ANative.h
            Source/Plugin/Preamp610A/Native/Preamp610AView.cpp
            Source/Plugin/Preamp610A/Native/Preamp610AView.h
            ${_vst3_sdk_sources})
        target_include_directories(Preamp610ATests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/Source/Plugin/Preamp610A/Native"
            "${_vst3_sdk_dir}")
        target_compile_definitions(Preamp610ATests PRIVATE
            _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE NOMINMAX PREAMP610A_UI_TESTING)
        if(MSVC)
            target_compile_options(Preamp610ATests PRIVATE /utf-8 /W3)
        endif()
        target_link_libraries(Preamp610ATests PRIVATE gdiplus ole32 user32 gdi32)
        minimixer_optimize_release(Preamp610ATests)
        set_target_properties(Preamp610ATests PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/release")
        foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
            string(TOUPPER "${config}" config_upper)
            set_target_properties(Preamp610ATests PROPERTIES
                "RUNTIME_OUTPUT_DIRECTORY_${config_upper}" "${CMAKE_CURRENT_SOURCE_DIR}/release")
        endforeach()
    endif()

    if(MINIMIXER_BUILD_PREAMP610A_TESTS)
        add_executable(Preamp610AReferenceProbe
            Source/Plugin/Preamp610A/Tests/Preamp610AReferenceProbe.cpp
            "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/hostclasses.cpp"
            "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp"
            ${_vst3_sdk_sources})
        target_include_directories(Preamp610AReferenceProbe PRIVATE "${_vst3_sdk_dir}")
        target_compile_definitions(Preamp610AReferenceProbe PRIVATE
            _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE NOMINMAX)
        if(MSVC)
            target_compile_options(Preamp610AReferenceProbe PRIVATE /utf-8 /W3)
        endif()
        target_link_libraries(Preamp610AReferenceProbe PRIVATE ole32)
        set_target_properties(Preamp610AReferenceProbe PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/release")
        foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
            string(TOUPPER "${config}" config_upper)
            set_target_properties(Preamp610AReferenceProbe PROPERTIES
                "RUNTIME_OUTPUT_DIRECTORY_${config_upper}" "${CMAKE_CURRENT_SOURCE_DIR}/release")
        endforeach()
    endif()

    option(MINIMIXER_BUILD_FET1176_TESTS "Build standalone 1176 DSP and VST3 state tests" OFF)
    if(MINIMIXER_BUILD_FET1176_TESTS)
        add_executable(FET1176DspTests
            Source/Plugin/FET1176/Tests/Fet1176DspTests.cpp
            Source/Plugin/FET1176/Native/RevDNetwork.cpp
            Source/Plugin/FET1176/Native/RevDNetwork.h
            Source/Plugin/FET1176/Native/Fet1176Dsp.cpp
            Source/Plugin/FET1176/Native/Fet1176Dsp.h)
        target_include_directories(FET1176DspTests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/Source/Plugin/FET1176/Native")
        target_compile_definitions(FET1176DspTests PRIVATE
            _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE NOMINMAX)
        if(MSVC)
            target_compile_options(FET1176DspTests PRIVATE /utf-8 /W3)
        endif()
        minimixer_optimize_release(FET1176DspTests)

        add_executable(FET1176StateTests
            Source/Plugin/FET1176/Tests/Fet1176StateTests.cpp
            Source/Plugin/FET1176/Native/RevDNetwork.cpp
            Source/Plugin/FET1176/Native/RevDNetwork.h
            Source/Plugin/FET1176/Native/Fet1176Dsp.cpp
            Source/Plugin/FET1176/Native/Fet1176Dsp.h
            Source/Plugin/FET1176/Native/Fet1176Native.cpp
            Source/Plugin/FET1176/Native/Fet1176Native.h
            Source/Plugin/FET1176/Native/Fet1176View.cpp
            Source/Plugin/FET1176/Native/Fet1176View.h
            ${_vst3_sdk_sources})
        target_include_directories(FET1176StateTests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/Source/Plugin/FET1176/Native"
            "${_vst3_sdk_dir}")
        target_compile_definitions(FET1176StateTests PRIVATE
            _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE NOMINMAX)
        if(MSVC)
            target_compile_options(FET1176StateTests PRIVATE /utf-8 /W3)
        endif()
        target_link_libraries(FET1176StateTests PRIVATE gdiplus ole32 user32 gdi32)
        minimixer_optimize_release(FET1176StateTests)

        add_executable(FET1176ReferenceProbe
            Source/Plugin/FET1176/Tests/Fet1176ReferenceProbe.cpp
            "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/hostclasses.cpp"
            "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp"
            ${_vst3_sdk_sources})
        target_include_directories(FET1176ReferenceProbe PRIVATE "${_vst3_sdk_dir}")
        target_compile_definitions(FET1176ReferenceProbe PRIVATE
            _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE NOMINMAX)
        if(MSVC)
            target_compile_options(FET1176ReferenceProbe PRIVATE /utf-8 /W3)
        endif()
        target_link_libraries(FET1176ReferenceProbe PRIVATE ole32)
    endif()

    minimixer_add_native_vst3(VoiceDenoiseNative "Voice Denoise"
        Source/Plugin/VoiceDenoise/Native/VoiceDenoiseNative.cpp
        Source/Plugin/VoiceDenoise/Native/VoiceDenoiseNative.h
        Source/Plugin/VoiceDenoise/Native/VoiceDenoiseView.cpp
        Source/Plugin/VoiceDenoise/Native/VoiceDenoiseView.h
        Source/Plugin/VoiceDenoise/Native/MonoDenoiseEngine.cpp
        Source/Plugin/VoiceDenoise/Native/MonoDenoiseEngine.h
        Source/Plugin/VoiceDenoise/Native/CausalFilterBank.cpp
        Source/Plugin/VoiceDenoise/Native/CausalFilterBank.h
        Source/Plugin/VoiceDenoise/Native/FftPathB.cpp
        Source/Plugin/VoiceDenoise/Native/FftPathB.h
        Source/Plugin/VoiceDenoise/Native/CausalVoiceModel.cpp
        Source/Plugin/VoiceDenoise/Native/CausalVoiceModel.h
        Source/Plugin/VoiceDenoise/Native/NoiseProfileEstimator.cpp
        Source/Plugin/VoiceDenoise/Native/NoiseProfileEstimator.h
        Source/Plugin/VoiceDenoise/Native/VoiceDenoiseModelWeights.h
        Source/Plugin/VoiceDenoise/Native/VoiceDenoiseState.h)

    # PianoVocoder：128 个琴键频率切片的音量驱动 128 个无泛音正弦键，自带 Win32/GDI+ 面板。
    minimixer_add_native_vst3(PianoVocoderNative "PianoVocoder"
        Source/Plugin/PianoVocoder/Native/PianoVocoderNative.cpp
        Source/Plugin/PianoVocoder/Native/PianoVocoderNative.h
        Source/Plugin/PianoVocoder/Native/PianoVocoderView.cpp
        Source/Plugin/PianoVocoder/Native/PianoVocoderView.h)
    set_target_properties(PianoVocoderNative PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/release"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/release")
    foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
        string(TOUPPER "${config}" config_upper)
        set_target_properties(PianoVocoderNative PROPERTIES
            "RUNTIME_OUTPUT_DIRECTORY_${config_upper}" "${CMAKE_CURRENT_SOURCE_DIR}/release"
            "LIBRARY_OUTPUT_DIRECTORY_${config_upper}" "${CMAKE_CURRENT_SOURCE_DIR}/release")
    endforeach()
endif()

# ==============================================================================
# 3. 独立 MiniMixer VST3（VST3 SDK + Win32/GDI+，不链接 JUCE）
# ==============================================================================
if(WIN32 AND NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    minimixer_add_native_vst3(MiniMixerVST3_VST3 "MiniMixer"
        Source/Plugin/MiniMixer/Native/NativeVST3.cpp
        Source/Plugin/MiniMixer/Native/NativeVST3.h
        Source/Plugin/MiniMixer/Native/MiniMixerNative.cpp
        Source/Plugin/MiniMixer/Native/MiniMixerNative.h
        Source/Plugin/MiniMixer/Native/MiniMixerView.cpp
        Source/Plugin/MiniMixer/Native/MiniMixerView.h
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/hostclasses.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/hostclasses.h"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/pluginterfacesupport.h"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/module.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/module.h"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/module_win32.cpp")

    target_compile_definitions(MiniMixerVST3_VST3 PRIVATE
        MINIMIXER_STANDALONE_PLUGIN=1
        MINIMIXER_VERSION_MAJOR=${MINIMIXER_VERSION_MAJOR}
        MINIMIXER_VERSION_MINOR=${MINIMIXER_VERSION_MINOR}
        MINIMIXER_VERSION_PATCH=${MINIMIXER_VERSION_PATCH}
        MINIMIXER_DISPLAY_VERSION="${MINIMIXER_DISPLAY_VERSION}")
    target_link_libraries(MiniMixerVST3_VST3 PRIVATE shell32)
endif()

# ==============================================================================
# 3.2 独立 SpatialMixer VST3（8 通道 + 双耳渲染，内部宿主 VST3 子插件）
#     对外仍是 2 进 2 出，内部把立体声上混到 8 条虚拟音箱通道，
#     每条通道可串联 VST3 子插件，最后经双耳渲染输出给耳机。
# ==============================================================================
if(WIN32 AND NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    minimixer_add_native_vst3(SpatialMixerVST3 "SpatialMixer"
        Source/Plugin/SpatialMixer/Native/BinauralDecoder.h
        Source/Plugin/SpatialMixer/Native/SpatialMixerNative.cpp
        Source/Plugin/SpatialMixer/Native/SpatialMixerNative.h
        Source/Plugin/SpatialMixer/Native/SpatialMixerView.cpp
        Source/Plugin/SpatialMixer/Native/SpatialMixerView.h
        Source/Plugin/MiniMixer/Native/NativeVST3.cpp
        Source/Plugin/MiniMixer/Native/NativeVST3.h
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/hostclasses.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/hostclasses.h"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/pluginterfacesupport.h"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/module.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/module.h"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/module_win32.cpp")

    target_compile_definitions(SpatialMixerVST3 PRIVATE
        MINIMIXER_VERSION_MAJOR=${MINIMIXER_VERSION_MAJOR}
        MINIMIXER_VERSION_MINOR=${MINIMIXER_VERSION_MINOR}
        MINIMIXER_VERSION_PATCH=${MINIMIXER_VERSION_PATCH}
        MINIMIXER_DISPLAY_VERSION="${MINIMIXER_DISPLAY_VERSION}")
    target_link_libraries(SpatialMixerVST3 PRIVATE shell32)
endif()

# ==============================================================================
# 3.3 独立 SUB Harmonic VST3
#     从 SpatialMixer 的 SUB 总线抽出的次谐波生成器：低频检测、低八度合成、
#     输出电平和仅 SUB 监听；不依赖 HRIR、上混或 VST3 子插件宿主。
# ==============================================================================
if(WIN32 AND NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    minimixer_add_native_vst3(SubHarmonicNative "SUB Harmonic"
        Source/Plugin/SubHarmonic/Native/SubHarmonicDsp.h
        Source/Plugin/SubHarmonic/Native/SubHarmonicNative.cpp
        Source/Plugin/SubHarmonic/Native/SubHarmonicNative.h
        Source/Plugin/SubHarmonic/Native/SubHarmonicView.cpp
        Source/Plugin/SubHarmonic/Native/SubHarmonicView.h)
endif()

# ==============================================================================
# 3.5 沙箱原型：独立进程托管插件 + 共享内存音频通道
#     仅用于验证「插件崩溃不影响主程序」与跨进程实时性，
#     不链接进 MiniMixer，也不随主程序发布。
# ==============================================================================
if(WIN32 AND NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(_sandbox_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/Source/Sandbox")

    function(minimixer_add_sandbox_target target)
        target_include_directories(${target} PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/Source"
            "${_vst3_sdk_dir}")

        target_compile_definitions(${target} PRIVATE
            _CRT_SECURE_NO_WARNINGS
            UNICODE
            _UNICODE
            NOMINMAX)

        if(MSVC)
            target_compile_options(${target} PRIVATE /utf-8 /W3)
        endif()

        minimixer_optimize_release(${target})
        target_link_libraries(${target} PRIVATE shell32 ole32 user32 gdi32 avrt winmm)
    endfunction()

    add_executable(MiniMixerSandboxHost WIN32
        "${_sandbox_source_dir}/SandboxHostMain.cpp"
        "${_sandbox_source_dir}/SandboxProtocol.h"
        Source/Plugin/MiniMixer/Native/NativeVST3.cpp
        Source/Plugin/MiniMixer/Native/NativeVST3.h
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/hostclasses.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/module.cpp"
        "${_vst3_sdk_dir}/public.sdk/source/vst/hosting/module_win32.cpp"
        ${_vst3_sdk_sources})
    minimixer_add_sandbox_target(MiniMixerSandboxHost)

    add_executable(MiniMixerSandboxTest
        "${_sandbox_source_dir}/SandboxTest.cpp"
        "${_sandbox_source_dir}/SandboxClient.cpp"
        "${_sandbox_source_dir}/SandboxClient.h"
        "${_sandbox_source_dir}/SandboxProtocol.h")
    minimixer_add_sandbox_target(MiniMixerSandboxTest)
endif()

# ==============================================================================
# 4. 主程序 MiniMixer (GUI app)
# ==============================================================================
set(MINIMIXER_OUTPUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../MiniMixer" CACHE PATH
    "MiniMixer 主程序及随附文件的输出目录")

# MiniMixer 主程序固定为 64 位。
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    juce_add_gui_app(MiniMixer
        VERSION     ${MINIMIXER_VERSION}
        COMPANY_NAME ""
        PRODUCT_NAME "MiniMixer"
        IS_SYNTHESIZER          FALSE
        NEEDS_MIDI_INPUT        FALSE
        NEEDS_MIDI_OUTPUT       FALSE
        IS_MIDI_EFFECT          FALSE
        EDITOR_WANTS_KEYBOARD_FOCUS FALSE)

    # 托盘图标直接编译进主程序，运行时不依赖 exe 同目录下的 assets 文件。
    juce_add_binary_data(MiniMixerTrayAssets
        SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/assets/minixer_06_warm_orange.png")
    target_link_libraries(MiniMixer PRIVATE MiniMixerTrayAssets)

    # 主程序和 POST_BUILD 随附文件统一直接输出到发布目录；显式设置各配置，
    # 避免 Visual Studio 自动追加 Release/Debug 子目录。
    set_target_properties(MiniMixer PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${MINIMIXER_OUTPUT_DIR}")

    foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
        string(TOUPPER "${config}" config_upper)
        set_target_properties(MiniMixer PROPERTIES
            "RUNTIME_OUTPUT_DIRECTORY_${config_upper}" "${MINIMIXER_OUTPUT_DIR}")
    endforeach()

    # 应用图标（Windows .ico）。JUCE 的 ICON_BIG 在 Windows 上会调用 juceaide 转换图片格式，
    # 因此这里直接生成 resources.rc 并链接，避免对输入格式的额外要求。
    if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/minixer_06_warm_orange.ico")
        set(_minixer_rc "${CMAKE_CURRENT_BINARY_DIR}/MiniMixer_generated_resources.rc")
        file(WRITE "${_minixer_rc}"
            "// Auto-generated by CMake\n"
            "IDI_ICON1 ICON \"${CMAKE_CURRENT_SOURCE_DIR}/assets/minixer_06_warm_orange.ico\"\n")
        target_sources(MiniMixer PRIVATE "${_minixer_rc}")
    endif()

    target_sources(MiniMixer PRIVATE ${_minixer_sources})

    # 沙箱原型：主程序侧的进程外节点 + 宿主可执行文件随构建复制到输出目录。
    if(WIN32 AND TARGET MiniMixerSandboxHost)
        target_sources(MiniMixer PRIVATE
            Source/Plugin/SandboxPluginNode.cpp
            Source/Plugin/SandboxPluginNode.h
            Source/Sandbox/SandboxClient.cpp
            Source/Sandbox/SandboxClient.h
            Source/Sandbox/SandboxProtocol.h)

        # 这些源文件不在 _minixer_sources 中，需单独强制包含 UTF-8 版 TRANS 定义，
        # 否则其中的中文字面量会按 ASCII 解析，写进日志后变成乱码。
        if(MSVC)
            set_property(SOURCE Source/Plugin/SandboxPluginNode.cpp APPEND PROPERTY COMPILE_OPTIONS
                "/FI\"${CMAKE_CURRENT_SOURCE_DIR}/Source/Utf8Text.h\"")
        endif()

        add_dependencies(MiniMixer MiniMixerSandboxHost)

        add_custom_command(TARGET MiniMixer POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:MiniMixerSandboxHost>"
                "$<TARGET_FILE_DIR:MiniMixer>/MiniMixerSandboxHost.exe")
    endif()

    if(WIN32)
        # 主程序只随附两个原生效果器；MiniMixer.vst3 保留独立目标，按需单独构建。
        add_dependencies(MiniMixer ToneGeneratorNative LimiterNative)
    endif()

    # 随主程序部署：两个原生 VST3 均为单文件，直接复制。
    if(WIN32)
        add_custom_command(TARGET ToneGeneratorNative POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:MiniMixer>/Plugins"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:ToneGeneratorNative>"
                "$<TARGET_FILE_DIR:MiniMixer>/Plugins/Tone Generator.vst3")

        add_custom_command(TARGET LimiterNative POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:MiniMixer>/Plugins"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:LimiterNative>"
                "$<TARGET_FILE_DIR:MiniMixer>/Plugins/LimiterCompressor.vst3")
        # 原生目标直接生成 Windows 单文件 VST3，只同步到主程序的 Plugins 目录。
        add_custom_command(TARGET MiniMixerVST3_VST3 POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:MiniMixer>/Plugins"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:MiniMixerVST3_VST3>"
                "$<TARGET_FILE_DIR:MiniMixer>/Plugins/MiniMixer.vst3")
    endif()

    target_include_directories(MiniMixer PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Source
        ${CMAKE_CURRENT_SOURCE_DIR}/JuceLibraryCode
        ${_asio_include_dir}
        ${JUCE_DIR}/modules/juce_audio_processors_headless/format_types/VST3_SDK)

    # C++/WinRT 头文件（用于 BluetoothAudioManager 调用 Windows.Media.Audio.AudioPlaybackConnection API）
    if(WIN32)
        # 查找 Windows SDK cppwinrt 目录
        if(NOT DEFINED _cppwinrt_include_dir)
            # 优先用 CMake 提供的 CMAKE_WINDOWS_KITS_10_DIR
            set(_sdk_root "")
            if(DEFINED CMAKE_WINDOWS_KITS_10_DIR AND EXISTS "${CMAKE_WINDOWS_KITS_10_DIR}/Include")
                set(_sdk_root "${CMAKE_WINDOWS_KITS_10_DIR}")
            else()
                # 用注册表查 (x86) Program Files 路径，避免 $ENV{ProgramFiles(x86)} 括号解析问题
                get_filename_component(_pfx86_dir
                    "[HKEY_LOCAL_MACHINE\\SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion;ProgramFilesDir]"
                    ABSOLUTE CACHE)
                set(_sdk_candidate "${_pfx86_dir}/Windows Kits/10")
                if(EXISTS "${_sdk_candidate}/Include")
                    set(_sdk_root "${_sdk_candidate}")
                elseif(EXISTS "$ENV{ProgramFiles}/Windows Kits/10/Include")
                    set(_sdk_root "$ENV{ProgramFiles}/Windows Kits/10")
                endif()
            endif()

            if(_sdk_root)
                # 取版本号最高的 Include 子目录
                file(GLOB _sdk_include_dirs LIST_DIRECTORIES true "${_sdk_root}/Include/*")
                set(_best_sdk "")
                set(_best_version "0.0.0.0")
                foreach(_d IN LISTS _sdk_include_dirs)
                    get_filename_component(_ver "${_d}" NAME)
                    if(_ver MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+\\.[0-9]+$" AND _ver VERSION_GREATER _best_version)
                        set(_best_version "${_ver}")
                        set(_best_sdk "${_d}")
                    endif()
                endforeach()
                if(_best_sdk AND EXISTS "${_best_sdk}/cppwinrt/winrt/base.h")
                    set(_cppwinrt_include_dir "${_best_sdk}/cppwinrt")
                    message(STATUS "MiniMixer: 启用 C++/WinRT 支持: ${_cppwinrt_include_dir}")
                endif()
            endif()
        endif()

        if(_cppwinrt_include_dir)
            target_include_directories(MiniMixer PRIVATE "${_cppwinrt_include_dir}")
            # /await 在 MSVC 14.52+ 已 deprecated，改用 _SILENCE_EXPERIMENTAL 宏抑制警告
            target_compile_definitions(MiniMixer PRIVATE _SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS)
            target_link_libraries(MiniMixer PRIVATE windowsapp ole32 uuid)
            target_compile_definitions(MiniMixer PRIVATE MINIMIXER_WITH_WINRT=1)
        else()
            message(STATUS "MiniMixer: 未找到 C++/WinRT 头文件，蓝牙音频功能将被编译时禁用")
            target_compile_definitions(MiniMixer PRIVATE MINIMIXER_WITH_WINRT=0)
        endif()
    endif()

    target_compile_definitions(MiniMixer PRIVATE
        JUCE_STRICT_REFCOUNTEDPOINTER=1
        JUCE_PLUGINHOST_VST3=1
        JUCE_ASIO=1
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        # 界面只用 PNG/JPEG，录音与回放只用 WAV，关闭其余编解码器以缩减体积
        JUCE_USE_WEBP=0
        JUCE_USE_FLAC=0
        JUCE_USE_OGGVORBIS=0
        # 窗口、默认图像和垂直同步均使用软件路径，避免 Direct2D/Direct3D 初始化；需要对应 JUCE 补丁。
        JUCE_DEFAULT_RENDERING_ENGINE=0
        DONT_SET_USING_JUCE_NAMESPACE=1
        # 版本号统一由 CMake 顶部派生，通过编译宏注入代码
        MINIMIXER_VERSION_MAJOR=${MINIMIXER_VERSION_MAJOR}
        MINIMIXER_VERSION_MINOR=${MINIMIXER_VERSION_MINOR}
        MINIMIXER_VERSION_PATCH=${MINIMIXER_VERSION_PATCH}
        MINIMIXER_DISPLAY_VERSION="${MINIMIXER_DISPLAY_VERSION}")

    if(MSVC)
        target_compile_definitions(MiniMixer PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_compile_options(MiniMixer PRIVATE /utf-8 /W4)
        minimixer_optimize_release (MiniMixer)
    else()
        target_compile_options(MiniMixer PRIVATE -Wall -Wextra)
    endif()

    # 只对本工程源文件强制包含 UTF-8 版本的 TRANS 定义（不能作用于 JUCE 模块源文件）
    if(MSVC)
        set_property(SOURCE ${_minixer_sources} APPEND PROPERTY COMPILE_OPTIONS
            "/FI\"${CMAKE_CURRENT_SOURCE_DIR}/Source/Utf8Text.h\"")
    endif()

    target_link_libraries(MiniMixer PRIVATE
        juce::juce_audio_basics
        juce::juce_audio_devices
        juce::juce_audio_formats
        juce::juce_audio_processors
        juce::juce_audio_utils
        juce::juce_core
        juce::juce_data_structures
        juce::juce_events
        juce::juce_graphics
        juce::juce_gui_basics)

    if(WIN32)
        target_link_libraries(MiniMixer PRIVATE setupapi newdev cfgmgr32 advapi32 dwmapi ole32 shell32 winmm)
    endif()
endif()

# 公开签名的 ASIOVADPRO 4 设备版是主程序唯一随附的虚拟音频驱动。
if(WIN32 AND TARGET MiniMixer)
    set(_asiovadpro_driver_dir
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ASIOLinkProFIX-0.2/driver-variants/x64/4devices_8channels")
    set(_asiovadpro_script_dir "${CMAKE_CURRENT_SOURCE_DIR}/Tools/AsioVadProProbe")
    if(EXISTS "${_asiovadpro_driver_dir}/asiovadpro.inf"
       AND EXISTS "${_asiovadpro_driver_dir}/asiovadpro.sys"
       AND EXISTS "${_asiovadpro_driver_dir}/asiovadpro.cat")
        add_custom_command(TARGET MiniMixer POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "$<TARGET_FILE_DIR:MiniMixer>/ASIOVADPRO/Driver"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${_asiovadpro_driver_dir}/asiovadpro.inf"
                "${_asiovadpro_driver_dir}/asiovadpro.sys"
                "${_asiovadpro_driver_dir}/asiovadpro.cat"
                "$<TARGET_FILE_DIR:MiniMixer>/ASIOVADPRO/Driver"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${_asiovadpro_script_dir}/Install-AsioVadPro.ps1"
                "${_asiovadpro_script_dir}/Remove-AsioVadPro.ps1"
                "$<TARGET_FILE_DIR:MiniMixer>/ASIOVADPRO")
    endif()
endif()

# ==============================================================================
# 5. 安装/打包辅助（可选）
# ==============================================================================
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    install(TARGETS MiniMixer
        RUNTIME DESTINATION bin)
endif()
