# Build and test SentinelSender

Use a native C++20 toolchain and Git. On macOS, install the Xcode command-line tools with `xcode-select --install`. On 64-bit Raspberry Pi OS, install `build-essential`, `git`, `python3`, and `python3-venv` with APT. The supported configurations use Apple Clang on macOS and GCC on Linux ARM64.

The presets require CMake 3.28 or newer and Ninja. To use the same tool versions as CI, install them into an isolated environment from the repository root.

```sh
python3 -m venv build/dev-tools
build/dev-tools/bin/python -m pip install 'cmake==3.31.10' 'ninja==1.13.0'
. build/dev-tools/bin/activate
```

Configure, build, and test from the repository root.

```sh
cmake --preset dev
cmake --build --preset dev --parallel 2
ctest --preset dev
build/dev/cli/sentinel-sender --help
build/dev/cli/sentinel-sender --version
```

Use the `sanitize` preset with the same three commands for AddressSanitizer and UndefinedBehaviorSanitizer. CI runs both presets on Linux ARM64 and macOS. It also checks formatting, runs clang-tidy 18 against project-owned targets, and checks the [generated policy](cpp-migration.md#policy-compiler-adoption).

If Apple Clang reports a missing standard header such as `cstddef` and the selected SDK contains it, point the affected preset at the SDK's C++ headers.

```sh
cmake --preset dev "-DCMAKE_CXX_FLAGS=-isystem $(xcrun --show-sdk-path)/usr/include/c++/v1"
```

## Dependency cache

CMake downloads the source archives in `cmake/Dependencies.cmake` and verifies their SHA-256 hashes. The first configure of each preset needs network access. Keep `build/<preset>/_deps/` to reuse its populated sources. Once populated, rebuild that preset offline with:

```sh
cmake --preset dev -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build --preset dev --clean-first --parallel 2
ctest --preset dev
```

Use `-DFETCHCONTENT_FULLY_DISCONNECTED=OFF` after changing dependency pins, or configure in a fresh build directory. Presets keep independent dependency builds so debug and sanitized objects do not mix.

## Test layout

Place a Catch2 unit test beside the implementation it exercises as `<unit>_test.cpp`. Exercise calculations, input boundaries, and state transitions directly as those units are added. Integration tests live under `tests/` and use CTest discovery. Store recorded controller replies under `tests/fixtures/controller/` and use `TemporaryDirectory` for isolated filesystem tests.

The initial fixture contains a Genmitsu status report observed on the lab unit. The integration smoke test exercises the pinned libraries with that fixture and a temporary directory. The CLI tests cover help, version, and an invalid option. These tests run with the controller disconnected.
