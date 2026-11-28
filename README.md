# Magnes (`mag`)

Magnes is a clean-room, minimalist modal terminal editor powered by [`editcore`](vendor/editcore) (`libeditcore`) and embedded LuaJIT.

## Building & Testing

Requires a C99 compiler (`clang` or `gcc`), `make` (or `cmake`), and `luajit` (discoverable via `pkg-config`).

### Make

```sh
make            # Build build/mag
make test       # Build and run unit/integration tests
make san        # Run tests under AddressSanitizer + UndefinedBehaviorSanitizer
make clean      # Remove build artifacts
```

### CMake

```sh
cmake -B build-cmake && cmake --build build-cmake && ctest --test-dir build-cmake --output-on-failure
```

### Quick Smoke Check

```sh
./build/mag --version
./build/mag --selftest
```
