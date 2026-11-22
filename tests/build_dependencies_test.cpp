#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <catch2/catch_test_macros.hpp>
#include <mbedtls/sha256.h>
#include <nlohmann/json.hpp>
#include <toml++/toml.hpp>

#include "temporary_directory.hpp"

TEST_CASE("Pinned build dependencies handle a recorded controller reply") {
    const auto source = std::filesystem::path{SENTINEL_TEST_SOURCE_DIR};
    const auto profile =
        toml::parse_file((source / "fixtures/machines/genmitsu-4040.toml").string());
    REQUIRE(profile["machine"]["controller"].value<std::string>() == "grbl");

    std::ifstream input(source / "tests/fixtures/controller/genmitsu_4040_status.txt",
                        std::ios::binary);
    REQUIRE(input.is_open());
    const std::string reply{std::istreambuf_iterator<char>{input}, {}};
    const std::vector<unsigned char> bytes(reply.begin(), reply.end());
    constexpr auto expected_hash = std::to_array<unsigned char>({
        0xc2, 0xbe, 0x64, 0x5c, 0x01, 0x04, 0xb3, 0x1c, 0xdb, 0xac, 0x7b,
        0xc2, 0x32, 0x65, 0x54, 0xa4, 0x9b, 0x3f, 0x2f, 0x23, 0x24, 0x7e,
        0x58, 0x5e, 0x75, 0x23, 0x5e, 0x88, 0xb1, 0x9c, 0x4c, 0x7b,
    });
    std::array<unsigned char, expected_hash.size()> hash{};
    REQUIRE(mbedtls_sha256(bytes.data(), bytes.size(), hash.data(), 0) == 0);
    CHECK(hash == expected_hash);

    const sentinel::tests::TemporaryDirectory scratch;
    const auto record = scratch.path() / "reply.json";
    boost::asio::io_context context;
    boost::asio::post(context, [&record, &reply] {
        std::ofstream output(record);
        output << nlohmann::json{{"reply", reply}};
        output.close();
        REQUIRE(output.good());
    });
    REQUIRE(context.run() == 1);

    std::ifstream saved(record);
    REQUIRE(saved.is_open());
    CHECK(nlohmann::json::parse(saved).at("reply") == reply);
}
