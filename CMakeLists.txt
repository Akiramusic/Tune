cmake_minimum_required(VERSION 3.24)

project(SPIRIT_TUNE VERSION 0.1.0 LANGUAGES C CXX)

option(SPIRIT_ENABLE_EXPERIMENTAL_PSOLA_MARK_CAPTURE
       "Run the experimental pitch-mark analyser inside RealtimeTuner (CPU profiling only)" OFF)
option(SPIRIT_ENABLE_EXPERIMENTAL_PSOLA_SHADOW
       "Enable the isolated non-audible PSOLA shadow-evaluation components" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)
FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 8.0.6
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(JUCE)

FetchContent_Declare(
    signalsmith_stretch
    GIT_REPOSITORY https://github.com/Signalsmith-Audio/signalsmith-stretch.git
    GIT_TAG 88061fd4eda56a2353c5d65c74aa3f4ccf76f9da
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(signalsmith_stretch)

juce_add_plugin(SpiritTune
    COMPANY_NAME "Akira Music"
    BUNDLE_ID com.akiramusic.spirittune
    PLUGIN_MANUFACTURER_CODE Akir
    PLUGIN_CODE Sptu
    PLUGIN_NAME "SPIRIT TUNE"
    PRODUCT_NAME "SPIRIT TUNE"
    VST3_CATEGORIES Fx
    AU_MAIN_TYPE kAudioUnitType_Effect
    DESCRIPTION "Local-first vocal tuning and creative pitch plugin"
    FORMATS AU VST3
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
)

# Signalsmith's Accelerate backend includes legacy Apple SDK headers that
# declare names such as Point and Component. Do not inject "using namespace
# juce" globally from the generated JuceHeader.h.
target_compile_definitions(SpiritTune PUBLIC DONT_SET_USING_JUCE_NAMESPACE=1)

juce_generate_juce_header(SpiritTune)

target_include_directories(SpiritTune PRIVATE ${signalsmith_stretch_SOURCE_DIR})

target_sources(SpiritTune PRIVATE
    Source/PitchEngine.cpp
    Source/PitchMotion.h
    Source/VocalTransientGuard.h
    Source/SignalsmithConfiguration.h
    Source/PitchMarkAnalyzer.h
    Source/PsolaWindow.h
    Source/PsolaGrainScheduler.h
    Source/PsolaGrainRenderer.h
    Source/PsolaPitchMarkAdapter.h
    Source/PsolaPitchMarkTracker.h
    Source/PsolaAnalysisClock.h
    Source/PsolaMarkQualityGate.h
    Source/PsolaHybridTransition.h
    Source/PsolaHybridLatency.h
    Source/PsolaHybridPhaseProbe.h
    Source/PsolaShadowEngine.h
    Source/RealtimeTuner.cpp
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp
)

target_compile_definitions(SpiritTune PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    SPIRIT_ENABLE_EXPERIMENTAL_PSOLA_MARK_CAPTURE=$<BOOL:${SPIRIT_ENABLE_EXPERIMENTAL_PSOLA_MARK_CAPTURE}>
    SPIRIT_ENABLE_EXPERIMENTAL_PSOLA_SHADOW=$<BOOL:${SPIRIT_ENABLE_EXPERIMENTAL_PSOLA_SHADOW}>
)

target_link_libraries(SpiritTune PRIVATE
    juce::juce_audio_utils
    juce::juce_dsp
    signalsmith-stretch
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags
)

include(CTest)
if(BUILD_TESTING)
    add_executable(SpiritTune_PitchTests
        Tests/PitchEngineTests.cpp
        Source/TransportTimeline.h
        Source/PitchMotion.h
        Source/VocalTransientGuard.h
        Source/PitchMarkAnalyzer.h
        Source/PsolaWindow.h
        Source/PsolaGrainScheduler.h
        Source/PitchEngine.cpp
    )
    target_compile_features(SpiritTune_PitchTests PRIVATE cxx_std_17)
    add_test(NAME SpiritTune_PitchTests COMMAND SpiritTune_PitchTests)
    add_executable(SpiritTune_ShifterQualityTests
        Tests/PitchShiftQualityTests.cpp
        Source/PitchMarkAnalyzer.h
        Source/PsolaWindow.h
        Source/PsolaGrainScheduler.h
        Source/PitchEngine.cpp
    )
    target_compile_features(SpiritTune_ShifterQualityTests PRIVATE cxx_std_17)
    target_include_directories(SpiritTune_ShifterQualityTests PRIVATE
        ${signalsmith_stretch_SOURCE_DIR}
    )
    target_link_libraries(SpiritTune_ShifterQualityTests PRIVATE signalsmith-stretch)
    add_test(NAME SpiritTune_ShifterQualityTests COMMAND SpiritTune_ShifterQualityTests)

    add_executable(SpiritTune_VocalCorpusEvaluator
        tools/vocal-corpus-eval.cpp
        Source/PitchEngine.cpp
    )
    target_compile_features(SpiritTune_VocalCorpusEvaluator PRIVATE cxx_std_17)

    add_executable(SpiritTune_VocalCorpusEvaluatorTests
        Tests/VocalCorpusEvaluationTests.cpp
        Source/PitchEngine.cpp
    )
    target_compile_features(SpiritTune_VocalCorpusEvaluatorTests PRIVATE cxx_std_17)
    add_test(NAME SpiritTune_VocalCorpusEvaluatorTests
             COMMAND SpiritTune_VocalCorpusEvaluatorTests)

    add_executable(SpiritTune_PsolaVocalDiagnostic
        tools/vocal-psola-diagnostic.cpp
        Source/PitchEngine.cpp
    )
    target_compile_features(SpiritTune_PsolaVocalDiagnostic PRIVATE cxx_std_17)

    add_executable(SpiritTune_PsolaVocalRenderer
        tools/vocal-psola-render.cpp
        Source/PitchEngine.cpp
    )
    target_compile_features(SpiritTune_PsolaVocalRenderer PRIVATE cxx_std_17)
    add_test(NAME SpiritTune_PsolaVocalRenderSelfTest
             COMMAND SpiritTune_PsolaVocalRenderer --self-test)

    add_executable(SpiritTune_VocalCorpusRenderer
        tools/vocal-corpus-render.cpp
        Source/PitchEngine.cpp
    )
    target_compile_features(SpiritTune_VocalCorpusRenderer PRIVATE cxx_std_17)
    target_include_directories(SpiritTune_VocalCorpusRenderer PRIVATE
        ${signalsmith_stretch_SOURCE_DIR}
    )
    target_link_libraries(SpiritTune_VocalCorpusRenderer PRIVATE signalsmith-stretch)

    add_executable(SpiritTune_VocalCorpusRendererTests
        Tests/VocalCorpusRenderTests.cpp
        Source/PitchEngine.cpp
    )
    target_compile_features(SpiritTune_VocalCorpusRendererTests PRIVATE cxx_std_17)
    target_include_directories(SpiritTune_VocalCorpusRendererTests PRIVATE
        ${signalsmith_stretch_SOURCE_DIR}
    )
    target_link_libraries(SpiritTune_VocalCorpusRendererTests PRIVATE signalsmith-stretch)
    add_test(NAME SpiritTune_VocalCorpusRendererTests
             COMMAND SpiritTune_VocalCorpusRendererTests)

    add_executable(SpiritTune_PsolaSchedulerTests
        Tests/PsolaGrainSchedulerTests.cpp
        Source/PsolaGrainScheduler.h
    )
    target_compile_features(SpiritTune_PsolaSchedulerTests PRIVATE cxx_std_17)
    add_test(NAME SpiritTune_PsolaSchedulerTests COMMAND SpiritTune_PsolaSchedulerTests)

    add_executable(SpiritTune_PsolaRendererTests
        Tests/PsolaGrainRendererTests.cpp
        Source/PsolaGrainRenderer.h
        Source/PsolaGrainScheduler.h
    )
    target_compile_features(SpiritTune_PsolaRendererTests PRIVATE cxx_std_17)
    add_test(NAME SpiritTune_PsolaRendererTests COMMAND SpiritTune_PsolaRendererTests)

    add_executable(SpiritTune_PsolaMarkQualityTests
        Tests/PsolaMarkQualityGateTests.cpp
        Source/PsolaMarkQualityGate.h
        Source/PitchMarkAnalyzer.h
        Source/PsolaPitchMarkTracker.h
    )
    target_compile_features(SpiritTune_PsolaMarkQualityTests PRIVATE cxx_std_17)
    add_test(NAME SpiritTune_PsolaMarkQualityTests COMMAND SpiritTune_PsolaMarkQualityTests)

    add_executable(SpiritTune_PsolaHybridTransitionTests
        Tests/PsolaHybridTransitionTests.cpp
        Source/PsolaHybridTransition.h
        Source/PsolaMarkQualityGate.h
        Source/PitchMarkAnalyzer.h
    )
    target_compile_features(SpiritTune_PsolaHybridTransitionTests PRIVATE cxx_std_17)
    add_test(NAME SpiritTune_PsolaHybridTransitionTests COMMAND SpiritTune_PsolaHybridTransitionTests)

    add_executable(SpiritTune_PsolaHybridLatencyTests
        Tests/PsolaHybridLatencyTests.cpp
        Source/PsolaHybridLatency.h
        Source/PsolaHybridTransition.h
        Source/PsolaGrainScheduler.h
        Source/PsolaMarkQualityGate.h
        Source/PitchMarkAnalyzer.h
    )
    target_compile_features(SpiritTune_PsolaHybridLatencyTests PRIVATE cxx_std_17)
    add_test(NAME SpiritTune_PsolaHybridLatencyTests COMMAND SpiritTune_PsolaHybridLatencyTests)

    add_executable(SpiritTune_PsolaHybridPhaseProbeTests
        Tests/PsolaHybridPhaseProbeTests.cpp
        Source/PsolaHybridPhaseProbe.h
        Source/PsolaHybridLatency.h
        Source/PsolaHybridTransition.h
        Source/PsolaGrainScheduler.h
        Source/PsolaMarkQualityGate.h
        Source/PitchMarkAnalyzer.h
    )
    target_compile_features(SpiritTune_PsolaHybridPhaseProbeTests PRIVATE cxx_std_17)
    add_test(NAME SpiritTune_PsolaHybridPhaseProbeTests COMMAND SpiritTune_PsolaHybridPhaseProbeTests)

    add_executable(SpiritTune_PsolaShadowEngineTests
        Tests/PsolaShadowEngineTests.cpp
        Source/PsolaShadowEngine.h
        Source/PsolaGrainRenderer.h
        Source/PsolaGrainScheduler.h
    )
    target_compile_features(SpiritTune_PsolaShadowEngineTests PRIVATE cxx_std_17)
    add_test(NAME SpiritTune_PsolaShadowEngineTests COMMAND SpiritTune_PsolaShadowEngineTests)

    add_executable(SpiritTune_PsolaMarkAdapterTests
        Tests/PsolaPitchMarkAdapterTests.cpp
        Source/PsolaPitchMarkAdapter.h
        Source/PsolaAnalysisClock.h
        Source/PsolaGrainScheduler.h
        Source/PitchMarkAnalyzer.h
    )
    target_compile_features(SpiritTune_PsolaMarkAdapterTests PRIVATE cxx_std_17)
    add_test(NAME SpiritTune_PsolaMarkAdapterTests COMMAND SpiritTune_PsolaMarkAdapterTests)
endif()
