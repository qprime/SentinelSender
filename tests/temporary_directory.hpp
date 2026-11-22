#ifndef SENTINEL_TESTS_TEMPORARY_DIRECTORY_HPP
#define SENTINEL_TESTS_TEMPORARY_DIRECTORY_HPP

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <system_error>

namespace sentinel::tests {

class TemporaryDirectory {
 public:
    TemporaryDirectory() {
        auto pattern = (std::filesystem::temp_directory_path() / "sentinel-test-XXXXXX").string();
        if (::mkdtemp(pattern.data()) == nullptr) {
            throw std::system_error(errno, std::generic_category(), "create test directory");
        }
        path_ = pattern;
    }

    ~TemporaryDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    TemporaryDirectory(TemporaryDirectory&&) = delete;
    TemporaryDirectory& operator=(TemporaryDirectory&&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
    std::filesystem::path path_;
};

}  // namespace sentinel::tests

#endif  // SENTINEL_TESTS_TEMPORARY_DIRECTORY_HPP
