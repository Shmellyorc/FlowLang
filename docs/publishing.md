# Publishing FlowLang projects

The six publish targets are Windows x86-64 and ARM64, Linux x86-64 and ARM64, and macOS Intel and Apple Silicon. Use **Publish target** in Studio to select one. **Run** and **Debug** execute on the current computer. The CLI uses the same compiler and linker preparation as Studio.

~~~sh
build/bin/flowlang targets
build/bin/flowlang publish "examples/json-inventory/JSON Inventory.project" \
  --target linux-x64 --output build/inventory
~~~

The publisher uses Clang from the configured LLVM release. Set the absolute path in **FLOWLANG_CLANG** to override the driver, for example on an installed Studio. Linux linking requires the target's system libraries and startup objects. Windows MSVC builds use the Windows SDK and Visual C++ runtime. Native macOS linking uses the SDK reported by **xcrun**. Use Xcode's linker and SDK for both Mac architectures. The macOS target is 14.4 or newer. The resulting programs use the target operating system's libraries and include the FlowLang runtime and collector.

## Cross-publishing kits

A kit contains FlowLang's runtime and BDWGC archives built for one target and the settings for a compatible Clang driver. The compiler can emit x86-64 and ARM64 objects from the same Studio build. The publisher needs the target SDK or sysroot at link time.

Configure a runtime-only build with a CMake toolchain file that sets the target operating system, architecture, C compiler, and SDK or sysroot. This build requires neither Qt nor LLVM libraries.

~~~sh
cmake -S . -B build-kit -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DFLOWLANG_RUNTIME_ONLY=ON -DCMAKE_TOOLCHAIN_FILE=/path/to/target.cmake
cmake --build build-kit
cmake --install build-kit --prefix /path/to/install
~~~

The archives are installed under **share/flowlang/kits/<target>**. For cross-publishing, put **link.json** alongside the archives. Its keys are **driver**, **args**, and the optional **windowsAbi**. Paths relative to the kit are supported for the driver, and **@KIT@** expands to the kit folder in arguments. Windows defaults to the MSVC ABI. Set **windowsAbi** to **gnu** when the archives and SDK come from LLVM-MinGW. On an Apple Silicon Mac, an Intel kit can use Intel runtime archives and the same Xcode SDK via **-isysroot**. On an Intel Mac, the reverse setup uses ARM64 runtime archives.

~~~json
{
  "driver": "/opt/llvm-23.1.6/bin/clang",
  "args": ["--sysroot=/opt/linux-arm64", "--gcc-toolchain=/opt/linux-arm64/usr"]
}
~~~

For Studio set **FLOWLANG_PUBLISH_KITS** to a directory containing the target folders, or configure **FLOWLANG_PUBLISH_KITS_DIR** at build time. The CLI also accepts **--kits /path/to/kits**. An installed Studio can also find kits under its installation prefix.

## Verify a published build

The native publishing workflow builds Studio and runs JSON Inventory on each of the six runner configurations. It checks the executable format and machine type and compares the program's generated report with the expected bytes. Run the same check locally as follows.

~~~sh
python3 tests/published_inventory.py --flowlang build/bin/flowlang \
  --target linux-x64 --artifacts build/published/linux-x64
~~~

Run the executable from a folder containing **inventory.json**. It writes **restock.txt** there. The verifier supports emulator argument prefixes for local cross checks. Use **--format-only** when the executable cannot be run on the current host.
