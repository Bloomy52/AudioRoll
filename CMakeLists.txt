cmake_minimum_required(VERSION 3.21)
project(AudioRoll VERSION 1.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.8 REQUIRED COMPONENTS Gui Quick QuickControls2 Multimedia Concurrent ShaderTools GuiPrivate)
qt_standard_project_setup(REQUIRES 6.8)

include(cmake/AudioRollOut.cmake)

if(APPLE)
    enable_language(OBJCXX)
endif()

add_library(audioroll-core STATIC
    src/midi.cpp
    src/midi_synth.cpp
    src/wav.cpp
    src/ffmpeg_audio.cpp
    src/rollhints.cpp
    src/loudness.cpp
    src/spectrogram.cpp
    src/basic_pitch.cpp
    src/stem_separator.cpp
    src/aer.cpp
    src/aer_events.cpp
    src/aer_listen.cpp
    src/aer_percussion.cpp
    src/aer_repeats.cpp
)
target_include_directories(audioroll-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_features(audioroll-core PUBLIC cxx_std_20)
target_link_libraries(audioroll-core PUBLIC Qt6::Core)

if(APPLE)
    target_sources(audioroll-core PRIVATE src/basic_pitch_coreml.mm)
    set_source_files_properties(src/basic_pitch_coreml.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(audioroll-core PUBLIC "-framework CoreML" "-framework Foundation")

    set(BASIC_PITCH_MODEL_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/models/basic_pitch/nmp.mlpackage")
    set(BASIC_PITCH_MODEL_COMPILED "${CMAKE_CURRENT_BINARY_DIR}/nmp.mlmodelc")
    add_custom_command(
        OUTPUT "${BASIC_PITCH_MODEL_COMPILED}/coremldata.bin"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${BASIC_PITCH_MODEL_COMPILED}"
        COMMAND xcrun coremlcompiler compile "${BASIC_PITCH_MODEL_SRC}" "${CMAKE_CURRENT_BINARY_DIR}"
        DEPENDS
            "${BASIC_PITCH_MODEL_SRC}/Manifest.json"
            "${BASIC_PITCH_MODEL_SRC}/Data/com.apple.CoreML/model.mlmodel"
            "${BASIC_PITCH_MODEL_SRC}/Data/com.apple.CoreML/weights/weight.bin"
        COMMENT "Compiling Basic Pitch CoreML model"
        VERBATIM
    )
    add_custom_target(basic-pitch-model DEPENDS "${BASIC_PITCH_MODEL_COMPILED}/coremldata.bin")
    add_dependencies(audioroll-core basic-pitch-model)
    target_compile_definitions(audioroll-core PRIVATE
        AUDIOROLL_BASIC_PITCH_MODEL_DIR="${BASIC_PITCH_MODEL_COMPILED}")
else()
    target_sources(audioroll-core PRIVATE src/basic_pitch_stub.cpp)
endif()

# Optional vocal stem separation (HTDemucs on CoreML). Off by default: the model is large, so it is something you build
# yourself (tools/stems/README.md) and never part of the released builds.
option(AUDIOROLL_STEM_SEPARATION "Separate vocals with HTDemucs before transcribing (Apple Silicon only)" OFF)
set(AUDIOROLL_STEM_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/src/models/htdemucs/htdemucs_core.mlpackage" CACHE PATH
    "The converted HTDemucs network core, made by tools/stems/convert_htdemucs.py")
if(AUDIOROLL_STEM_SEPARATION)
    if(NOT APPLE)
        message(FATAL_ERROR "AUDIOROLL_STEM_SEPARATION needs macOS: the separator runs on CoreML.")
    endif()
    if(CMAKE_OSX_ARCHITECTURES)
        set(_stem_archs "${CMAKE_OSX_ARCHITECTURES}")
    else()
        set(_stem_archs "${CMAKE_SYSTEM_PROCESSOR}")
    endif()
    if(NOT _stem_archs STREQUAL "arm64")
        message(FATAL_ERROR "AUDIOROLL_STEM_SEPARATION needs an Apple Silicon (arm64) build, got '${_stem_archs}'. "
                            "Turn it off to build for Intel.")
    endif()
    if(NOT EXISTS "${AUDIOROLL_STEM_MODEL}/Manifest.json")
        message(FATAL_ERROR "AUDIOROLL_STEM_SEPARATION is on but there is no model at\n  ${AUDIOROLL_STEM_MODEL}\n"
                            "Build it first with tools/stems/convert_htdemucs.py (see tools/stems/README.md), or point "
                            "AUDIOROLL_STEM_MODEL at an existing .mlpackage.")
    endif()

    target_sources(audioroll-core PRIVATE src/stem_separator_coreml.mm)
    set_source_files_properties(src/stem_separator_coreml.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)

    set(STEM_MODEL_COMPILED "${CMAKE_CURRENT_BINARY_DIR}/htdemucs_core.mlmodelc")
    add_custom_command(
        OUTPUT "${STEM_MODEL_COMPILED}/coremldata.bin"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${STEM_MODEL_COMPILED}"
        COMMAND xcrun coremlcompiler compile "${AUDIOROLL_STEM_MODEL}" "${CMAKE_CURRENT_BINARY_DIR}"
        DEPENDS
            "${AUDIOROLL_STEM_MODEL}/Manifest.json"
            "${AUDIOROLL_STEM_MODEL}/Data/com.apple.CoreML/model.mlmodel"
            "${AUDIOROLL_STEM_MODEL}/Data/com.apple.CoreML/weights/weight.bin"
        COMMENT "Compiling the HTDemucs CoreML model"
        VERBATIM
    )
    add_custom_target(stem-separation-model DEPENDS "${STEM_MODEL_COMPILED}/coremldata.bin")
    add_dependencies(audioroll-core stem-separation-model)
    target_compile_definitions(audioroll-core PRIVATE AUDIOROLL_STEM_MODEL_DIR="${STEM_MODEL_COMPILED}")
else()
    target_sources(audioroll-core PRIVATE src/stem_separator_stub.cpp)
endif()

qt_add_library(audioroll-gui-backend STATIC
    gui/library.cpp
    gui/jobs.cpp
    gui/soundmodel.cpp
    gui/pcmdevice.cpp
    gui/spatialaudio.cpp
)
target_include_directories(audioroll-gui-backend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/gui)
target_link_libraries(audioroll-gui-backend PUBLIC audioroll-core Qt6::Core Qt6::Gui)
if(APPLE)
    target_sources(audioroll-gui-backend PRIVATE gui/spatialaudio.mm)
    set_source_files_properties(gui/spatialaudio.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(audioroll-gui-backend PUBLIC "-framework AVFoundation" "-framework CoreMedia" "-framework AudioToolbox")
endif()

set_source_files_properties(gui/qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_executable(AudioRoll MACOSX_BUNDLE gui/main.cpp gui/resources/AppIcon.icns)
set_target_properties(AudioRoll PROPERTIES
    OUTPUT_NAME "AudioRoll"
    MACOSX_BUNDLE_BUNDLE_NAME "AudioRoll"
    MACOSX_BUNDLE_GUI_IDENTIFIER "dev.audioroll.AudioRoll"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/gui/resources/Info.plist.in"
    MACOSX_BUNDLE_ICON_FILE "AppIcon.icns"
)
set_source_files_properties(gui/resources/AppIcon.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
if(WIN32)
    target_sources(AudioRoll PRIVATE gui/resources/audioroll.rc)
    set_source_files_properties(gui/resources/audioroll.rc PROPERTIES OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/gui/resources/audioroll.ico)
endif()
qt_add_resources(AudioRoll "app-icon" PREFIX "/" BASE gui/resources FILES gui/resources/audioroll-icon.png)
qt_add_resources(AudioRoll "app-fonts" PREFIX "/" BASE gui/resources FILES
    gui/resources/fonts/Figtree-Regular.ttf
    gui/resources/fonts/Figtree-Medium.ttf
    gui/resources/fonts/Figtree-SemiBold.ttf
    gui/resources/fonts/Figtree-Bold.ttf
    gui/resources/fonts/BricolageGrotesque-SemiBold.ttf
    gui/resources/fonts/BricolageGrotesque-Bold.ttf
    gui/resources/fonts/OFL-Figtree.txt
    gui/resources/fonts/OFL-BricolageGrotesque.txt
)

qt_add_qml_module(AudioRoll
    URI AudioRoll
    VERSION 1.0
    SOURCES
        gui/studio.cpp gui/studio.hpp
        gui/fallingview.cpp gui/fallingview.hpp
        gui/pianoroll.cpp gui/pianoroll.hpp
        gui/spectrumroll.cpp gui/spectrumroll.hpp
        gui/offscreenscene.cpp gui/offscreenscene.hpp
        gui/videoexporter.cpp gui/videoexporter.hpp
        gui/shapes.hpp gui/palette.hpp gui/tempomap.hpp
    QML_FILES
        gui/qml/Main.qml
        gui/qml/Theme.qml
        gui/qml/Sidebar.qml
        gui/qml/PianoRollView.qml
        gui/qml/StreamStage.qml
        gui/qml/TransportBar.qml
        gui/qml/RollFrame.qml
        gui/qml/KeyLabels.qml
        gui/qml/ExportPanel.qml
        gui/qml/ExportCard.qml
        gui/qml/Waveform.qml
        gui/qml/ExportScene.qml
        gui/qml/SpatialStagePanel.qml
        gui/qml/PillButton.qml
        gui/qml/PillComboBox.qml
        gui/qml/ToggleButton.qml
        gui/qml/UiText.qml
        gui/qml/Icon.qml
)

qt_add_shaders(AudioRoll "audioroll-shaders"
    PREFIX "/audioroll"
    BASE "gui"
    FILES
        gui/shaders/shape.vert
        gui/shaders/shape.frag
        gui/shaders/nv12.vert
        gui/shaders/nv12.frag
)

target_link_libraries(AudioRoll PRIVATE
    audioroll-gui-backend
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Multimedia
    Qt6::Concurrent
    Qt6::GuiPrivate
)

if(APPLE)
    target_sources(AudioRoll PRIVATE gui/mediakeys.mm gui/mediakeys.hpp)
    set_source_files_properties(gui/mediakeys.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(AudioRoll PRIVATE "-framework MediaPlayer")
    add_custom_command(TARGET AudioRoll POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:AudioRoll>/Contents/Resources"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "$<TARGET_BUNDLE_DIR:AudioRoll>/Contents/Resources/nmp.mlmodelc"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${BASIC_PITCH_MODEL_COMPILED}" "$<TARGET_BUNDLE_DIR:AudioRoll>/Contents/Resources/nmp.mlmodelc"
        COMMENT "Bundling Basic Pitch CoreML model into AudioRoll.app"
        VERBATIM)
    if(AUDIOROLL_STEM_SEPARATION)
        add_custom_command(TARGET AudioRoll POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -rf "$<TARGET_BUNDLE_DIR:AudioRoll>/Contents/Resources/htdemucs_core.mlmodelc"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${STEM_MODEL_COMPILED}" "$<TARGET_BUNDLE_DIR:AudioRoll>/Contents/Resources/htdemucs_core.mlmodelc"
            COMMENT "Bundling the HTDemucs CoreML model into AudioRoll.app"
            VERBATIM)
    endif()
endif()

audioroll_copy_to_out(AudioRoll)
audioroll_add_package_target()

include(CTest)
if(BUILD_TESTING)
    add_executable(spectrogram-test tests/spectrogram.cpp)
    target_link_libraries(spectrogram-test PRIVATE audioroll-core)
    add_test(NAME spectrogram COMMAND spectrogram-test)

    add_executable(aer-test tests/aer.cpp)
    target_link_libraries(aer-test PRIVATE audioroll-core)
    add_test(NAME aer COMMAND aer-test)

    add_executable(basic-pitch-test tests/basic_pitch.cpp)
    target_link_libraries(basic-pitch-test PRIVATE audioroll-core)
    add_test(NAME basic-pitch COMMAND basic-pitch-test)

    add_executable(stem-separator-test tests/stem_separator.cpp)
    target_link_libraries(stem-separator-test PRIVATE audioroll-core)
    add_test(NAME stem-separator COMMAND stem-separator-test)

    add_executable(rollhints-test tests/rollhints.cpp)
    target_link_libraries(rollhints-test PRIVATE audioroll-core)
    add_test(NAME rollhints COMMAND rollhints-test)

    add_executable(loudness-test tests/loudness.cpp)
    target_link_libraries(loudness-test PRIVATE audioroll-gui-backend)
    add_test(NAME loudness COMMAND loudness-test)

    add_executable(midi-read-test tests/midi_read.cpp)
    target_link_libraries(midi-read-test PRIVATE audioroll-core)
    add_test(NAME midi-read COMMAND midi-read-test)

    add_executable(gui-models-test tests/gui_models.cpp)
    target_link_libraries(gui-models-test PRIVATE audioroll-gui-backend)
    add_test(NAME gui-models COMMAND gui-models-test)

    add_executable(ffmpeg-audio-test tests/ffmpeg_audio.cpp)
    target_link_libraries(ffmpeg-audio-test PRIVATE audioroll-gui-backend)
    add_test(NAME ffmpeg-audio COMMAND ffmpeg-audio-test)

    add_executable(spatial-audio-test tests/spatial_audio.cpp)
    target_link_libraries(spatial-audio-test PRIVATE audioroll-gui-backend)
    add_test(NAME spatial-audio COMMAND spatial-audio-test)

    add_executable(video-export-test
        tests/video_export.cpp
        gui/videoexporter.cpp
        gui/offscreenscene.cpp
        gui/studio.cpp
        gui/fallingview.cpp
        gui/pianoroll.cpp
        gui/spectrumroll.cpp
    )
    target_include_directories(video-export-test PRIVATE gui)
    target_link_libraries(video-export-test PRIVATE
        audioroll-gui-backend
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Multimedia
        Qt6::Concurrent
        Qt6::GuiPrivate
    )
    add_test(NAME video-export COMMAND video-export-test)

    add_test(NAME gui-smoke COMMAND AudioRoll --smoke)
    set_tests_properties(gui-smoke PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
