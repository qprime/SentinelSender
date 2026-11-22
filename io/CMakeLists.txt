add_library(sentinel_io STATIC usb_serial.cpp)
target_include_directories(sentinel_io PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(sentinel_io PUBLIC sentinel_machine)
sentinel_configure_target(sentinel_io)
