# Building CardIngest

## Requirements

- Windows 10 or 11 x64
- Visual Studio 2022 Build Tools with the MSVC x64 toolchain
- CMake 3.25 or newer
- Ninja

Qt is not required. The desktop application uses Win32, Direct2D, DirectWrite, the Windows
Property System, and SetupAPI from the Windows SDK. SQLite and BLAKE3 sources are vendored.

When CMake and Ninja are installed by Visual Studio but are not on `PATH`, start a developer
environment first:

```powershell
cmd /c '"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 && powershell'
```

Then configure, build, and test:

```powershell
cmake --preset windows-msvc-debug
cmake --build --preset debug
ctest --preset debug
```

The resulting applications are `cardingest-cli.exe` and `cardingest-gui.exe` under the preset
build directory. The MSVC runtime and all third-party libraries are linked statically; only
Windows system DLLs are required at runtime.

For optimized binaries and the reproducible storage benchmark:

```powershell
cmake --preset windows-msvc-release
cmake --build --preset release
.\out\build\windows-msvc-release\cardingest-benchmark.exe 256 1000 .\out\benchmark
```

Every successful Release build automatically synchronizes an unpacked runnable application to
`release/CardIngest`:

```powershell
cmake --build --preset release
```

Creating a ZIP remains optional:

```powershell
cmake --install .\out\build\windows-msvc-release --prefix .\out\portable\CardIngest
cd .\out\build\windows-msvc-release
cpack -G ZIP
```

The package includes executables, documentation, fixtures, and database migrations. At runtime,
the catalog resolves migrations relative to the executable, so it does not depend on the source
tree. All executables embed a Windows 10/11 compatibility and long-path-aware manifest.
