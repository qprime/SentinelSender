add_library(sentinel_io STATIC usb_serial.cpp job_config.cpp journal.cpp journal_io.cpp journal_worker.cpp local_client.cpp local_server.cpp nut_monitor.cpp nut_protocol.cpp)
target_include_directories(sentinel_io PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(sentinel_io PUBLIC sentinel_machine
    PRIVATE tomlplusplus::tomlplusplus nlohmann_json::nlohmann_json MbedTLS::mbedcrypto)
sentinel_configure_target(sentinel_io)
