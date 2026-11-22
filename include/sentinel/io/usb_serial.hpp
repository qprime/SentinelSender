#ifndef SENTINEL_IO_USB_SERIAL_HPP
#define SENTINEL_IO_USB_SERIAL_HPP

#include <memory>
#include <string>

#include "sentinel/machine/byte_stream.hpp"

namespace sentinel::io {

inline constexpr unsigned kGrblBaudRate = 115200;

[[nodiscard]] std::unique_ptr<machine::ByteStream> make_usb_serial(
    std::string device_path, unsigned baud_rate = kGrblBaudRate);

}  // namespace sentinel::io

#endif  // SENTINEL_IO_USB_SERIAL_HPP
