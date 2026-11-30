# Build and test SentinelSender

Use a native C++20 toolchain and Git. On macOS, install the Xcode command-line tools with `xcode-select --install`. On 64-bit Raspberry Pi OS, install `build-essential`, `git`, `python3`, and `python3-venv` with APT. Linux ARM64 with GCC is the target. Apple Clang on macOS is a local development option.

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
build/dev/service/sentinel-service --help
build/dev/cli/sentinel-sender --help
build/dev/cli/sentinel-sender --version
```

Use the `sanitize` preset with the same three commands for AddressSanitizer and UndefinedBehaviorSanitizer. Hosted CI runs both presets on Ubuntu 24.04 ARM64. A separate Ubuntu job checks formatting with clang-format 18, runs clang-tidy 18 on project-owned targets, and verifies the generated policy. See [policy maintenance](cpp-migration.md#policy-compiler-adoption).

### macOS SDK headers

If Apple Clang reports a missing standard header such as `cstddef` and the selected SDK contains it, point the affected preset at the SDK's C++ headers.

```sh
cmake --preset dev "-DCMAKE_CXX_FLAGS=-isystem $(xcrun --show-sdk-path)/usr/include/c++/v1"
```

Run the binaries from the build tree using the [configuration example](contracts/journal.md#configuration) and [command guide](contracts/commands.md). Use the [release workflow](workflows/release.md) for target installation and acceptance.

## Verify a change

1. Run the relevant checks locally before pushing. For C++ changes, use the presets above to exercise affected behavior and check the formatting, static analysis, and generated policy that apply to the change.
2. Push the reviewed and locally verified change to `main`. In GitHub Actions, find the run for the exact landed commit SHA and check the ARM64 development, sanitizer, and policy and lint jobs.
3. Diagnose failures and verify the revision that contains the fixes. Record the tests run and share the passing CI link in the [issue closeout](workflows/review.md#close-the-ticket).

## Dependency cache

CMake downloads the source archives in `cmake/Dependencies.cmake` and verifies their SHA-256 hashes. The first configure of each preset needs network access. Keep `build/<preset>/_deps/` to reuse its populated sources. Once populated, rebuild that preset offline with:

```sh
cmake --preset dev -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build --preset dev --clean-first --parallel 2
ctest --preset dev
```

Use `-DFETCHCONTENT_FULLY_DISCONNECTED=OFF` after changing dependency pins, or configure in a fresh build directory. Presets keep independent dependency builds so debug and sanitized objects do not mix.

## Test layout

Place a Catch2 unit test beside the implementation it exercises as `<unit>_test.cpp`. Exercise calculations, input boundaries, and state transitions directly. Compare calculations against independently derived values. Use recorded controller replies and injected failures where needed to verify ordering and persistence. Integration tests live under `tests/` and use CTest discovery. Store recorded controller replies under `tests/fixtures/controller/` and use `TemporaryDirectory` for isolated filesystem tests.

The suite covers GRBL framing and flow control, job state and journal faults, the service and CLI, NUT interruptions, and checkpoint recovery. Process tests use local Unix sockets and a pseudo-terminal that simulates GRBL. Power tests use a local NUT simulator. CTest requires permission to open those local endpoints and runs without a connected CNC. The separate [controller probe](contracts/controller.md#verification) opens a real serial device only when invoked explicitly.
