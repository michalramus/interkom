# The server only mixes and needs no audio device.
add_executable(interkom-server src/server_main.cpp)
target_link_libraries(interkom-server PRIVATE interkom_core)
target_compile_options(interkom-server PRIVATE ${INTERKOM_WARNINGS})
