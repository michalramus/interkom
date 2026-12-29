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

# Qt6 tray client, next to the CLI. AUTO builds it when Qt6 is found; ON requires Qt6; OFF skips it.
set(INTERKOM_BUILD_TRAY "AUTO" CACHE STRING "Build the Qt6 tray client: AUTO, ON or OFF")
set_property(CACHE INTERKOM_BUILD_TRAY PROPERTY STRINGS AUTO ON OFF)
set(INTERKOM_TRAY_ENABLED FALSE)
if(NOT INTERKOM_BUILD_TRAY STREQUAL "OFF" AND NOT INTERKOM_BUILD_TRAY STREQUAL "0" AND NOT INTERKOM_BUILD_TRAY STREQUAL "FALSE")
    if(INTERKOM_BUILD_TRAY STREQUAL "AUTO")
        find_package(Qt6 QUIET COMPONENTS Widgets)
    else()
        find_package(Qt6 REQUIRED COMPONENTS Widgets)
    endif()
    if(Qt6_FOUND)
        set(INTERKOM_TRAY_ENABLED TRUE)
    else()
        message(STATUS "interkom: Qt6 Widgets not found, skipping tray client")
    endif()
endif()
if(INTERKOM_TRAY_ENABLED)
    add_executable(interkom-client-tray
        tray/tray_main.cpp
        tray/TrayController.cpp
        tray/TrayIcons.cpp
        tray/LevelDialog.cpp
        src/audio/SystemAudioDevice.cpp
        ${INTERKOM_AUDIO_SOURCES}
    )
    set_target_properties(interkom-client-tray PROPERTIES
        AUTOMOC ON
        WIN32_EXECUTABLE ON
        MACOSX_BUNDLE ON
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/tray/Info.plist.in
        MACOSX_BUNDLE_BUNDLE_NAME interkom
        MACOSX_BUNDLE_GUI_IDENTIFIER org.interkom.client-tray
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
    )
    target_include_directories(interkom-client-tray PRIVATE src tray)
    target_link_libraries(interkom-client-tray PRIVATE interkom_core Qt6::Widgets ${INTERKOM_AUDIO_LIBS})
    target_compile_options(interkom-client-tray PRIVATE ${INTERKOM_WARNINGS})
endif()
