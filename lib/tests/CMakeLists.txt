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

add_executable(server_config_test server_config_test.cpp)
target_link_libraries(server_config_test PRIVATE interkom_core)
target_compile_definitions(server_config_test PRIVATE INTERKOM_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(server_config_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME server_config COMMAND server_config_test)

add_executable(server_config_v2_test server_config_v2_test.cpp)
target_link_libraries(server_config_v2_test PRIVATE interkom_core)
target_compile_definitions(server_config_v2_test PRIVATE INTERKOM_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(server_config_v2_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME server_config_v2 COMMAND server_config_v2_test)

add_executable(client_config_test client_config_test.cpp)
target_link_libraries(client_config_test PRIVATE interkom_core Threads::Threads)
target_compile_definitions(client_config_test PRIVATE INTERKOM_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(client_config_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME client_config COMMAND client_config_test)

add_executable(cli_test cli_test.cpp)
target_link_libraries(cli_test PRIVATE interkom_core)
target_compile_options(cli_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME cli COMMAND cli_test)

add_executable(state_db_test state_db_test.cpp)
target_link_libraries(state_db_test PRIVATE interkom_core)
target_compile_definitions(state_db_test PRIVATE INTERKOM_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(state_db_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME state_db COMMAND state_db_test)

add_executable(key_state_db_test key_state_db_test.cpp)
target_link_libraries(key_state_db_test PRIVATE interkom_core)
target_compile_definitions(key_state_db_test PRIVATE INTERKOM_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(key_state_db_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME key_state_db COMMAND key_state_db_test)

add_executable(dsp_test dsp_test.cpp)
target_link_libraries(dsp_test PRIVATE interkom_core)
target_compile_options(dsp_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME dsp COMMAND dsp_test)

add_executable(routing_test routing_test.cpp)
target_link_libraries(routing_test PRIVATE interkom_core)
target_compile_options(routing_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME routing COMMAND routing_test)

add_executable(udp_socket_test udp_socket_test.cpp)
target_link_libraries(udp_socket_test PRIVATE interkom_core)
target_compile_options(udp_socket_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME udp_socket COMMAND udp_socket_test)

add_executable(rtp_demux_test rtp_demux_test.cpp)
target_link_libraries(rtp_demux_test PRIVATE interkom_core Threads::Threads)
target_compile_options(rtp_demux_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME rtp_demux COMMAND rtp_demux_test)

add_executable(mix_engine_test mix_engine_test.cpp)
target_link_libraries(mix_engine_test PRIVATE interkom_core Threads::Threads)
target_compile_options(mix_engine_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME mix_engine COMMAND mix_engine_test)

add_executable(routing_input_test routing_input_test.cpp)
target_link_libraries(routing_input_test PRIVATE interkom_core)
target_compile_options(routing_input_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME routing_input COMMAND routing_input_test)

add_executable(session_registry_test session_registry_test.cpp)
target_link_libraries(session_registry_test PRIVATE interkom_core)
target_compile_options(session_registry_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME session_registry COMMAND session_registry_test)

add_executable(websocket_test websocket_test.cpp)
target_link_libraries(websocket_test PRIVATE interkom_core)
target_compile_options(websocket_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME websocket COMMAND websocket_test)

add_executable(control_server_test control_server_test.cpp)
target_link_libraries(control_server_test PRIVATE interkom_core Threads::Threads)
target_compile_options(control_server_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME control_server COMMAND control_server_test)

add_executable(udp_control_test udp_control_test.cpp)
target_link_libraries(udp_control_test PRIVATE interkom_core Threads::Threads)
target_compile_options(udp_control_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME udp_control COMMAND udp_control_test)

add_executable(server_core_test server_core_test.cpp)
target_link_libraries(server_core_test PRIVATE interkom_core)
target_compile_options(server_core_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME server_core COMMAND server_core_test)

add_executable(server_e2e_test server_e2e_test.cpp)
target_link_libraries(server_e2e_test PRIVATE interkom_core Threads::Threads)
target_compile_options(server_e2e_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME server_e2e COMMAND server_e2e_test)

add_executable(server_commands_test server_commands_test.cpp)
target_link_libraries(server_commands_test PRIVATE interkom_core)
target_compile_options(server_commands_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME server_commands COMMAND server_commands_test)

add_executable(config_watcher_test config_watcher_test.cpp)
target_link_libraries(config_watcher_test PRIVATE interkom_core)
target_compile_options(config_watcher_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME config_watcher COMMAND config_watcher_test)

add_executable(server_reload_test server_reload_test.cpp)
target_link_libraries(server_reload_test PRIVATE interkom_core)
target_compile_options(server_reload_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME server_reload COMMAND server_reload_test)

add_executable(rtp_packet_test rtp_packet_test.cpp)
target_link_libraries(rtp_packet_test PRIVATE interkom_core)
target_compile_options(rtp_packet_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME rtp_packet COMMAND rtp_packet_test)

add_executable(client_rtp_socket_test client_rtp_socket_test.cpp)
target_link_libraries(client_rtp_socket_test PRIVATE interkom_core Threads::Threads)
target_compile_options(client_rtp_socket_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME client_rtp_socket COMMAND client_rtp_socket_test)

add_executable(wake_signal_test wake_signal_test.cpp)
target_link_libraries(wake_signal_test PRIVATE interkom_core Threads::Threads)
target_compile_options(wake_signal_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME wake_signal COMMAND wake_signal_test)

add_executable(client_media_test client_media_test.cpp)
target_link_libraries(client_media_test PRIVATE interkom_core Threads::Threads)
target_compile_options(client_media_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME client_media COMMAND client_media_test)

add_executable(client_session_test client_session_test.cpp)
target_link_libraries(client_session_test PRIVATE interkom_core Threads::Threads)
target_compile_options(client_session_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME client_session COMMAND client_session_test)

add_executable(cli_commands_test cli_commands_test.cpp)
target_link_libraries(cli_commands_test PRIVATE interkom_core)
target_compile_options(cli_commands_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME cli_commands COMMAND cli_commands_test)

add_executable(media_mute_rule_test media_mute_rule_test.cpp)
target_link_libraries(media_mute_rule_test PRIVATE interkom_core)
target_compile_options(media_mute_rule_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME media_mute_rule COMMAND media_mute_rule_test)

add_executable(client_app_test client_app_test.cpp)
target_link_libraries(client_app_test PRIVATE interkom_core)
target_compile_options(client_app_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME client_app COMMAND client_app_test)

add_executable(tray_menu_model_test tray_menu_model_test.cpp)
target_link_libraries(tray_menu_model_test PRIVATE interkom_core)
target_compile_options(tray_menu_model_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME tray_menu_model COMMAND tray_menu_model_test)

add_executable(audio_format_test audio_format_test.cpp)
target_link_libraries(audio_format_test PRIVATE interkom_core)
target_compile_options(audio_format_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME audio_format COMMAND audio_format_test)

add_executable(routing_v2_test routing_v2_test.cpp)
target_link_libraries(routing_v2_test PRIVATE interkom_core)
target_compile_options(routing_v2_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME routing_v2 COMMAND routing_v2_test)

add_executable(session_table_v2_test session_table_v2_test.cpp)
target_link_libraries(session_table_v2_test PRIVATE interkom_core)
target_compile_options(session_table_v2_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME session_table_v2 COMMAND session_table_v2_test)

add_executable(server_v2_test server_v2_test.cpp)
target_link_libraries(server_v2_test PRIVATE interkom_core)
target_compile_options(server_v2_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME server_v2 COMMAND server_v2_test)

add_executable(server_core_v2_test server_core_v2_test.cpp)
target_link_libraries(server_core_v2_test PRIVATE interkom_core)
target_compile_options(server_core_v2_test PRIVATE ${INTERKOM_WARNINGS})
add_test(NAME server_core_v2 COMMAND server_core_v2_test)
