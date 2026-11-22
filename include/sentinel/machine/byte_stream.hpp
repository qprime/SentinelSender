#ifndef SENTINEL_MACHINE_BYTE_STREAM_HPP
#define SENTINEL_MACHINE_BYTE_STREAM_HPP

#include <cstddef>
#include <functional>
#include <string>

#include <boost/asio/any_io_executor.hpp>
#include <boost/system/error_code.hpp>

namespace sentinel::machine {

class ByteStream {
 public:
    using OpenHandler = std::function<void(boost::system::error_code)>;
    using ReadHandler = std::function<void(boost::system::error_code, std::string)>;
    using WriteHandler = std::function<void(boost::system::error_code, std::size_t)>;

    virtual ~ByteStream() = default;

    // The caller serializes initiation. Completions may run on a different executor.
    virtual void async_open(boost::asio::any_io_executor executor, OpenHandler handler) = 0;
    virtual void async_read(ReadHandler handler) = 0;
    virtual void async_write(std::string bytes, WriteHandler handler) = 0;
    // Cancel pending operations and allow a later open on the same object.
    virtual void close() noexcept = 0;

 protected:
    ByteStream() = default;
    ByteStream(const ByteStream&) = default;
    ByteStream& operator=(const ByteStream&) = default;
    ByteStream(ByteStream&&) = default;
    ByteStream& operator=(ByteStream&&) = default;
};

}  // namespace sentinel::machine

#endif  // SENTINEL_MACHINE_BYTE_STREAM_HPP
