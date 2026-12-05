# PixelTrunk

A fast, native C++20 / Qt 6 desktop asset organizer for indie game developers.

**Official Release & Downloads:** [https://chirsid.itch.io/pixeltrunk](https://chirsid.itch.io/pixeltrunk)

## Overview

PixelTrunk is a native Windows desktop application built with C++20, Qt 6 Widgets, and SQLite 3 for browsing, organizing, tagging, and managing game development assets.

## Repository Structure

- `src/` — Core engine (`core/`), Windows platform integration (`platform/`), and Qt 6 UI (`ui/`).
- `tests/` — Unit and integration test suites.
- `bench/` — Performance benchmark harness.
- `resources/` — Application manifest, Windows resource file, Qt resource definitions, and UI icons.
- `scripts/` — Build environment setup and release packaging scripts.
- `third_party/` — Bundled SQLite 3 amalgamation.
- `licenses/` — Third-party notices and LGPL/GPL compliance materials.
- `docs/` — Data migration, rollback, and security/licensing documentation.

## Building

See [BUILD_INSTRUCTIONS.md](BUILD_INSTRUCTIONS.md) for prerequisites, toolchain setup, and CMake build commands.

## Architecture & Documentation

- [ARCHITECTURE.md](ARCHITECTURE.md)
- [SAFETY_CONTRACTS.md](SAFETY_CONTRACTS.md)
- [PERFORMANCE_BENCHMARKS.md](PERFORMANCE_BENCHMARKS.md)
- [FEATURE_PARITY.md](FEATURE_PARITY.md)

## License

PixelTrunk is licensed under the GNU General Public License v3.0 (GPLv3).

You are free to use, study, modify and redistribute PixelTrunk under the terms of this license.

Third-party components remain subject to their respective licenses. See the `licenses/` directory for details.
