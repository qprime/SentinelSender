#include "sentinel/io/usb_serial.hpp"

#include <array>
#include <cerrno>
#include <cstddef>
#include <utility>

#include <boost/asio/buffer.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/serial_port.hpp>
#include <boost/asio/write.hpp>
#include <sys/ioctl.h>
#include <termios.h>

namespace sentinel::io {
namespace {

constexpr std::size_t kReadBytes = 4096;
constexpr unsigned kDataBits = 8;

void close_port(boost::asio::serial_port& port, bool exclusive) noexcept {
    boost::system::error_code ignored;
    [[maybe_unused]] const auto cancellation = port.cancel(ignored);
    if (exclusive && port.is_open()) {
        // Some devices retain the exclusive flag while the peer still has the terminal open.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        [[maybe_unused]] const auto unlocked = ::ioctl(port.native_handle(), TIOCNXCL);
    }
    [[maybe_unused]] const auto closure = port.close(ignored);
}

class UsbSerial final : public machine::ByteStream {
 public:
    UsbSerial(std::string device_path, unsigned baud_rate)
        : device_path_(std::move(device_path)), baud_rate_(baud_rate) {}

    ~UsbSerial() override {
        if (const auto port = std::move(port_)) {
            const auto exclusive = exclusive_;
            try {
                boost::asio::dispatch(port->get_executor(),
                                      [port, exclusive] { close_port(*port, exclusive); });
            } catch (...) {
                // If scheduling fails, make a best effort to release the descriptor.
                close_port(*port, exclusive);
            }
        }
    }

    UsbSerial(const UsbSerial&) = delete;
    UsbSerial& operator=(const UsbSerial&) = delete;
    UsbSerial(UsbSerial&&) = delete;
    UsbSerial& operator=(UsbSerial&&) = delete;

    void async_open(boost::asio::any_io_executor executor, OpenHandler handler) override {
        port_ = std::make_shared<boost::asio::serial_port>(executor);
        boost::system::error_code error;
        error = port_->open(device_path_, error);
        if (!error) {
            error = configure();
            if (error) {
                close();
            }
        }
        boost::asio::post(executor, [handler = std::move(handler), error] { handler(error); });
    }

    void async_read(ReadHandler handler) override {
        const auto bytes = std::make_shared<std::array<char, kReadBytes>>();
        port_->async_read_some(boost::asio::buffer(*bytes),
                               [bytes, handler = std::move(handler)](
                                   boost::system::error_code error, std::size_t transferred) {
                                   handler(error, std::string{bytes->data(), transferred});
                               });
    }

    void async_write(std::string data, WriteHandler handler) override {
        const auto bytes = std::make_shared<const std::string>(std::move(data));
        boost::asio::async_write(*port_, boost::asio::buffer(*bytes),
                                 [port = port_, bytes, handler = std::move(handler)](
                                     boost::system::error_code error, std::size_t transferred) {
                                     static_cast<void>(port);
                                     handler(error, transferred);
                                 });
    }

    void close() noexcept override {
        if (auto port = std::exchange(port_, {})) {
            close_port(*port, std::exchange(exclusive_, false));
        }
    }

 private:
    boost::system::error_code configure() {
        using Options = boost::asio::serial_port_base;
        boost::system::error_code error;
        const auto descriptor = port_->native_handle();
        // The POSIX ioctl declaration is variadic, including for TIOCEXCL.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        if (::ioctl(descriptor, TIOCEXCL) < 0) {
            return {errno, boost::system::generic_category()};
        }
        exclusive_ = true;
        termios attributes{};
        if (::tcgetattr(descriptor, &attributes) < 0) {
            return {errno, boost::system::generic_category()};
        }
        attributes.c_cflag &= ~static_cast<tcflag_t>(HUPCL);
        if (::tcsetattr(descriptor, TCSANOW, &attributes) < 0) {
            return {errno, boost::system::generic_category()};
        }
        error = port_->set_option(Options::baud_rate(baud_rate_), error);
        if (!error) {
            error = port_->set_option(Options::character_size(kDataBits), error);
        }
        if (!error) {
            error = port_->set_option(Options::parity(Options::parity::none), error);
        }
        if (!error) {
            error = port_->set_option(Options::stop_bits(Options::stop_bits::one), error);
        }
        if (!error) {
            error = port_->set_option(Options::flow_control(Options::flow_control::none), error);
        }
        return error;
    }

    std::shared_ptr<boost::asio::serial_port> port_;
    bool exclusive_ = false;
    std::string device_path_;
    unsigned baud_rate_;
};

}  // namespace

std::unique_ptr<machine::ByteStream> make_usb_serial(std::string device_path, unsigned baud_rate) {
    return std::make_unique<UsbSerial>(std::move(device_path), baud_rate);
}

}  // namespace sentinel::io
