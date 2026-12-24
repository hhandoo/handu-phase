# handuPHASE

handuPHASE is a cross-platform, open-source music production application. It is in early
development. Windows comes first; Linux and macOS follow.

## Status

**Pre-alpha: foundations only, not usable yet.** The repository currently holds the build
system, the empty core library skeletons and their test wiring. There is no application to run,
no audio output and no user interface. Nothing here is ready for making music, and file formats
and interfaces will change without notice.

## Offline promise

handuPHASE is fully offline, except an optional update check that is off unless you turn it on.
There is no telemetry, no account and no automatic upload of any kind.

Third-party plugins are outside this promise: they are software written by other people, they have
the same rights as your user account, handuPHASE does not vet them, and they can open network
connections of their own.

## Accessibility

Accessibility work has not started yet. No accessibility conformance claims are made.

## Building

Requirements:

- CMake 3.28 or newer and Ninja
- Windows: Visual Studio Build Tools with the MSVC x64 toolset (clang-cl optional)
- Linux: GCC or Clang with C++20 support
- Git (dependencies are fetched at configure time; see [docs/third-party.md](docs/third-party.md))

On Windows, open an "x64 Native Tools" developer command prompt so that the compiler and Ninja
are on `PATH`, then run:

```
cmake --preset win-msvc-debug
cmake --build --preset win-msvc-debug
ctest --preset win-msvc-debug
```

Or run configure, build and test in one step with a workflow preset:

```
cmake --workflow --preset win-msvc-ci
```

On Linux:

```
cmake --workflow --preset linux-gcc-release
```

Available configure presets:

| Preset | Platform | Compiler | Configuration |
|---|---|---|---|
| `win-msvc-debug` | Windows | MSVC | Debug |
| `win-msvc-release` | Windows | MSVC | Release |
| `win-msvc-asan` | Windows | MSVC | RelWithDebInfo, AddressSanitizer |
| `win-clangcl-release` | Windows | clang-cl | Release |
| `linux-gcc-release` | Linux | GCC | Release |
| `linux-clang-asan-ubsan` | Linux | Clang | RelWithDebInfo, AddressSanitizer and UndefinedBehaviorSanitizer |
| `linux-clang-tsan` | Linux | Clang | RelWithDebInfo, ThreadSanitizer |

Workflow presets: `win-msvc-ci`, `linux-gcc-release`, `linux-clang-asan-ubsan`,
`linux-clang-tsan`.

Build output goes to `out/build/<preset>`.

### Building without network access

Dependencies are fetched from their upstream repositories at pinned commits. To build offline,
clone each dependency at its pinned commit and point CMake at the local copies from a
`CMakeUserPresets.json` file in the repository root (this file is ignored by git):

```json
{
  "version": 6,
  "configurePresets": [
    {
      "name": "my-offline-debug",
      "inherits": "win-msvc-debug",
      "cacheVariables": {
        "FETCHCONTENT_FULLY_DISCONNECTED": "ON",
        "FETCHCONTENT_SOURCE_DIR_CATCH2": "D:/src/Catch2",
        "FETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON": "D:/src/json",
        "FETCHCONTENT_SOURCE_DIR_CLAP": "D:/src/clap"
      }
    }
  ]
}
```

The configure step checks that each local copy is at the pinned commit.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Every commit needs a Developer Certificate of Origin
sign-off. Please read the clean-room rule there before contributing.

Security issues: see [SECURITY.md](SECURITY.md). Please do not report them in public issues.

Community standards: see [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).

## Licence

handuPHASE is free software: you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation, either version 3 of the
License, or (at your option) any later version. See [LICENSE](LICENSE).

Copyright 2026 The handuPHASE contributors.
