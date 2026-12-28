add_library(interkom_core STATIC
    src/Config.cpp
    src/ConfigFile.cpp
    src/jitter/JitterBuffer.cpp
    src/Input.cpp
    src/Mixer.cpp
    src/jitter/Playout.cpp
    src/Subtractor.cpp
    src/ThreadPriority.cpp
    src/rtp/RTPStream.cpp
    src/rtp/RTPSender.cpp
    src/rtp/RTPReceiver.cpp
    src/protocol/Frame.cpp
)
target_include_directories(interkom_core PUBLIC src)
find_package(Threads REQUIRED)
target_link_libraries(interkom_core PUBLIC Threads::Threads)
target_compile_options(interkom_core PRIVATE ${INTERKOM_WARNINGS})

# uvgRTP: an installed copy wins, otherwise it is fetched and built in-tree
# without Crypto++ (no SRTP), so a fresh checkout needs nothing preinstalled.
include(FetchContent)
set(UVGRTP_DISABLE_CRYPTO ON CACHE BOOL "" FORCE)
set(UVGRTP_DISABLE_TESTS ON CACHE BOOL "" FORCE)
set(UVGRTP_DISABLE_EXAMPLES ON CACHE BOOL "" FORCE)
set(UVGRTP_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
set(UVGRTP_DISABLE_WERROR ON CACHE BOOL "" FORCE)
FetchContent_Declare(uvgrtp
    GIT_REPOSITORY https://github.com/ultravideo/uvgRTP.git
    GIT_TAG v4.0.1
    GIT_SHALLOW TRUE
    SYSTEM
    FIND_PACKAGE_ARGS
)
FetchContent_MakeAvailable(uvgrtp)
if(NOT TARGET uvgrtp::uvgrtp)
    # In-tree build: same name as the installed package, and its own
    # warnings are not ours to fix.
    add_library(uvgrtp::uvgrtp ALIAS uvgrtp)
    target_compile_options(uvgrtp PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-w>)
    # session.cc uses std::find_if without <algorithm>; GCC 14+ no longer pulls it in.
    target_compile_options(uvgrtp PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-include algorithm>)
endif()
target_link_libraries(interkom_core PUBLIC uvgrtp::uvgrtp)

if(INTERKOM_BUILD_TESTS)
    add_subdirectory(tests)
endif()
