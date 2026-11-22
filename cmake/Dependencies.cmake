include(FetchContent)

set(BOOST_INCLUDE_LIBRARIES asio)
FetchContent_Declare(boost SYSTEM EXCLUDE_FROM_ALL
    URL https://github.com/boostorg/boost/releases/download/boost-1.92.0/boost-1.92.0-cmake.tar.xz
    URL_HASH SHA256=9bed76128d4e46755dbe818487788c6fceb6f72b378f4daa49b7e1e600d9088d)

FetchContent_Declare(nlohmann_json SYSTEM EXCLUDE_FROM_ALL
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa)

FetchContent_Declare(tomlplusplus SYSTEM EXCLUDE_FROM_ALL
    URL https://codeload.github.com/marzer/tomlplusplus/tar.gz/refs/tags/v3.4.0
    URL_HASH SHA256=8517f65938a4faae9ccf8ebb36631a38c1cadfb5efa85d9a72e15b9e97d25155)

FetchContent_Declare(cli11 SYSTEM EXCLUDE_FROM_ALL
    URL https://github.com/CLIUtils/CLI11/releases/download/v2.7.2/CLI11-2.7.2-Source.tar.gz
    URL_HASH SHA256=0cb0ef44c4c7129ea972505ee81e6d09c71b2e7fe59ca3a13c47d8a994d682b2)

FetchContent_Declare(mbedtls SYSTEM EXCLUDE_FROM_ALL
    URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.7/mbedtls-3.6.7.tar.bz2
    URL_HASH SHA256=a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6)

FetchContent_MakeAvailable(boost nlohmann_json tomlplusplus cli11)

block()
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(ENABLE_PROGRAMS OFF)
    set(ENABLE_TESTING OFF)
    FetchContent_MakeAvailable(mbedtls)
endblock()

if(BUILD_TESTING)
    FetchContent_Declare(catch2 SYSTEM EXCLUDE_FROM_ALL
        URL https://codeload.github.com/catchorg/Catch2/tar.gz/refs/tags/v3.16.1
        URL_HASH SHA256=d16bd1b8b2364918bd472cb216394acb93bde6784890df0d91bccfb3f28d777d)
    FetchContent_MakeAvailable(catch2)
    include("${catch2_SOURCE_DIR}/extras/Catch.cmake")
endif()
