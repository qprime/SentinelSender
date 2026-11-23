add_library(sentinel_service STATIC command_protocol.cpp machine_service.cpp manual_commands.cpp
    job_commands.cpp recovery_commands.cpp recovery_workflow.cpp power.cpp serve.cpp)
target_include_directories(sentinel_service PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(sentinel_service PUBLIC sentinel_io PRIVATE nlohmann_json::nlohmann_json)
sentinel_configure_target(sentinel_service)

add_executable(sentinel-service main.cpp)
target_link_libraries(sentinel-service PRIVATE sentinel_service CLI11::CLI11)
sentinel_configure_target(sentinel-service)

if(BUILD_TESTING)
    add_executable(sentinel_service_tests recovery_workflow_test.cpp)
    target_link_libraries(sentinel_service_tests PRIVATE sentinel_service Catch2::Catch2WithMain)
    sentinel_configure_target(sentinel_service_tests)
    catch_discover_tests(sentinel_service_tests)
endif()
