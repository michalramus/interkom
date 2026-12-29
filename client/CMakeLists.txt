# The audio backend is picked by platform; without one the client is skipped.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(PULSE QUIET IMPORTED_TARGET libpulse)
endif()

if(WIN32)
    set(INTERKOM_AUDIO_SOURCES src/audio/wasapi.cpp)
    set(INTERKOM_AUDIO_LIBS ole32 avrt)
elseif(APPLE)
    set(INTERKOM_AUDIO_SOURCES src/audio/coreaudio.cpp)
    set(INTERKOM_AUDIO_LIBS
        "-framework AudioToolbox"
        "-framework AudioUnit"
        "-framework CoreAudio"
        "-framework CoreFoundation"
    )
elseif(TARGET PkgConfig::PULSE)
    set(INTERKOM_AUDIO_SOURCES src/audio/pulseaudio.cpp)
    set(INTERKOM_AUDIO_LIBS PkgConfig::PULSE)
else()
    message(STATUS "interkom: no audio backend found, skipping client")
    return()
endif()

add_executable(interkom-client-cli src/client_main.cpp src/audio/SystemAudioDevice.cpp ${INTERKOM_AUDIO_SOURCES})
target_include_directories(interkom-client-cli PRIVATE src)
target_link_libraries(interkom-client-cli PRIVATE interkom_core ${INTERKOM_AUDIO_LIBS})
target_compile_options(interkom-client-cli PRIVATE ${INTERKOM_WARNINGS})
