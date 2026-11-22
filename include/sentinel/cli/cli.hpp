#ifndef SENTINEL_CLI_CLI_HPP
#define SENTINEL_CLI_CLI_HPP

#include <iosfwd>

namespace sentinel::cli {

int run(int argument_count, const char* const* arguments, std::ostream& output,
        std::ostream& errors);

}  // namespace sentinel::cli

#endif  // SENTINEL_CLI_CLI_HPP
