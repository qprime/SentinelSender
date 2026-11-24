add_executable(sentinel_integration_tests build_dependencies_test.cpp job_controller_test.cpp job_journal_test.cpp power_test.cpp)
target_compile_definitions(sentinel_integration_tests PRIVATE
    SENTINEL_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(sentinel_integration_tests PRIVATE
    sentinel_io Boost::asio Catch2::Catch2WithMain MbedTLS::mbedcrypto nlohmann_json::nlohmann_json
    tomlplusplus::tomlplusplus)
sentinel_configure_target(sentinel_integration_tests)
catch_discover_tests(sentinel_integration_tests)

add_executable(sentinel_controller_probe controller_probe.cpp)
target_link_libraries(sentinel_controller_probe PRIVATE sentinel_io)
sentinel_configure_target(sentinel_controller_probe)

add_test(NAME cli_help COMMAND sentinel-sender --help)
add_test(NAME cli_version COMMAND sentinel-sender --version)

add_executable(sentinel_process_tests service_process_test.cpp)
target_compile_definitions(sentinel_process_tests PRIVATE
    SENTINEL_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    SENTINEL_TEST_SERVICE="$<TARGET_FILE:sentinel-service>"
    SENTINEL_TEST_CLI="$<TARGET_FILE:sentinel-sender>")
target_link_libraries(sentinel_process_tests PRIVATE sentinel_io Catch2::Catch2WithMain
    nlohmann_json::nlohmann_json)
add_dependencies(sentinel_process_tests sentinel-service sentinel-sender)
sentinel_configure_target(sentinel_process_tests)
catch_discover_tests(sentinel_process_tests)
