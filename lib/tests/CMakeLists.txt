add_executable(jitter_buffer_test jitter_buffer_test.cpp)
target_link_libraries(jitter_buffer_test PRIVATE interkom_core Threads::Threads) # concurrentAddAndPull
target_compile_options(jitter_buffer_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME jitter_buffer COMMAND jitter_buffer_test)

add_executable(buffer_test buffer_test.cpp)
target_link_libraries(buffer_test PRIVATE interkom_core)
target_compile_options(buffer_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME buffer COMMAND buffer_test)

add_executable(config_test config_test.cpp)
target_link_libraries(config_test PRIVATE interkom_core)
target_compile_options(config_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME config COMMAND config_test)

add_executable(config_file_test config_file_test.cpp)
target_link_libraries(config_file_test PRIVATE interkom_core)
target_compile_definitions(config_file_test PRIVATE INTERKOM_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(config_file_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME config_file COMMAND config_file_test)

add_executable(playout_test playout_test.cpp)
target_link_libraries(playout_test PRIVATE interkom_core)
target_compile_options(playout_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME playout COMMAND playout_test)

add_executable(protocol_test protocol_test.cpp)
target_link_libraries(protocol_test PRIVATE interkom_core)
target_compile_options(protocol_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME protocol COMMAND protocol_test)

add_executable(hcl_test hcl_test.cpp)
target_link_libraries(hcl_test PRIVATE interkom_core)
target_compile_options(hcl_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME hcl COMMAND hcl_test)
