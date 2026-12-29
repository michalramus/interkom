add_library(interkom_core STATIC
    src/Config.cpp
    src/audio/AudioFormat.cpp
    src/audio/ChunkReader.cpp
    src/config/ConfigReader.cpp
    src/config/DspConfigReader.cpp
    src/config/ServerConfigFile.cpp
    src/config/ServerConfigV2.cpp
    src/config/ClientConfigFile.cpp
    src/config/ConfigWatcher.cpp
    src/state/StateDb.cpp
    src/state/IsoTime.cpp
    src/state/KeyStateDb.cpp
    src/jitter/JitterBuffer.cpp
    src/Input.cpp
    src/Mixer.cpp
    src/mix/Routing.cpp
    src/mix/RoutingInput.cpp
    src/mix/MixEngine.cpp
    src/jitter/Playout.cpp
    src/Subtractor.cpp
    src/dsp/DspConfig.cpp
    src/dsp/Biquad.cpp
    src/dsp/Eq.cpp
    src/dsp/Compressor.cpp
    src/dsp/Limiter.cpp
    src/dsp/DspChain.cpp
    src/ThreadPriority.cpp
    src/rtp/UdpSocket.cpp
    src/rtp/RtpDemuxReceiver.cpp
    src/rtp/RtpPacket.cpp
    src/rtp/ClientRtpSocket.cpp
    src/client/ClientMedia.cpp
    src/protocol/Frame.cpp
    src/control/SessionRegistry.cpp
    src/control/WebSocket.cpp
    src/control/ControlServer.cpp
    src/control/ResponseCache.cpp
    src/control/UdpControlServer.cpp
    src/control/ServerProtocol.cpp
    src/server/ServerCommands.cpp
    src/server/ServerCore.cpp
    src/server/ServerReloader.cpp
    src/server/v2/RoutingV2.cpp
    src/server/v2/SessionTableV2.cpp
    src/server/v2/ServerCommandsV2.cpp
    src/server/v2/ServerCoreV2.cpp
    src/server/v2/ServerAppV2.cpp
    src/client/ClientEffectiveConfig.cpp
    src/client/ClientSession.cpp
    src/client/CliCommands.cpp
    src/client/ClientApp.cpp
    src/client/TrayMenuModel.cpp
    src/hcl/HclDocument.cpp
    src/hcl/HclValue.cpp
)
target_include_directories(interkom_core PUBLIC src)
find_package(Threads REQUIRED)
target_link_libraries(interkom_core PUBLIC Threads::Threads)
target_compile_options(interkom_core PRIVATE ${INTERKOM_WARNINGS})

include(FetchContent)

# tree-sitter runtime and the HCL grammar, built from their C sources as one small static lib.
# Pinned: tree-sitter v0.25.10 (da6fe9be), tree-sitter-hcl v1.2.0 (fad99186), both ABI 15.
FetchContent_Declare(tree_sitter
    GIT_REPOSITORY https://github.com/tree-sitter/tree-sitter.git
    GIT_TAG v0.25.10
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR no-cmake
)
FetchContent_Declare(tree_sitter_hcl
    GIT_REPOSITORY https://github.com/tree-sitter-grammars/tree-sitter-hcl.git
    GIT_TAG v1.2.0
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR no-cmake
)
FetchContent_MakeAvailable(tree_sitter tree_sitter_hcl)
add_library(interkom_tree_sitter STATIC
    ${tree_sitter_SOURCE_DIR}/lib/src/lib.c
    ${tree_sitter_hcl_SOURCE_DIR}/src/parser.c
    ${tree_sitter_hcl_SOURCE_DIR}/src/scanner.c
)
set_target_properties(interkom_tree_sitter PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON)
target_include_directories(interkom_tree_sitter PRIVATE ${tree_sitter_SOURCE_DIR}/lib/src ${tree_sitter_hcl_SOURCE_DIR}/src)
target_include_directories(interkom_tree_sitter SYSTEM PUBLIC ${tree_sitter_SOURCE_DIR}/lib/include)
# Third-party warnings are not ours to fix.
target_compile_options(interkom_tree_sitter PRIVATE $<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-w> $<$<C_COMPILER_ID:MSVC>:/W0>)
target_compile_definitions(interkom_tree_sitter PRIVATE $<$<C_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>)
target_link_libraries(interkom_core PRIVATE interkom_tree_sitter)

# Standalone asio (header-only) for the TCP control channel and UDP.
FetchContent_Declare(asio
    GIT_REPOSITORY https://github.com/chriskohlhoff/asio.git
    GIT_TAG asio-1-36-0
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR no-cmake
)
FetchContent_MakeAvailable(asio)
add_library(interkom_asio INTERFACE)
target_include_directories(interkom_asio SYSTEM INTERFACE ${asio_SOURCE_DIR}/asio/include)
target_compile_definitions(interkom_asio INTERFACE ASIO_STANDALONE ASIO_NO_DEPRECATED $<$<PLATFORM_ID:Windows>:_WIN32_WINNT=0x0A00>)
target_link_libraries(interkom_asio INTERFACE Threads::Threads $<$<PLATFORM_ID:Windows>:ws2_32 mswsock>)
target_link_libraries(interkom_core PUBLIC interkom_asio)

if(INTERKOM_BUILD_TESTS)
    add_subdirectory(tests)
endif()
