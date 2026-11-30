# FlowLang Studio downloads

The native publishing workflow produces a portable Studio archive for each target. Extract the Studio archive before launching it.

- Windows starts from `bin/FlowLangStudio.exe`.
- Linux starts from `bin/FlowLangStudio`. The archives target Ubuntu 24.04 and compatible desktop systems.
- macOS starts from `FlowLangStudio.app` on macOS 14.4 or newer. CI builds are ad-hoc signed and do not carry Apple notarization.

The archive includes Studio, its runtime, the FlowLang CLI, the LLVM publishing driver, and the examples. Studio can run and debug projects immediately. Native publishing additionally needs the host's system linker inputs. Install the appropriate system development libraries on Linux, the Visual Studio C++ tools and Windows SDK on Windows, or the Xcode command-line tools on macOS.

Open the inventory examples from `share/flowlang/examples`. In the macOS app, this folder is under `Contents/Resources`. Copy the full examples folder to a writable location before editing the projects. Inventory Audit imports a module from the neighboring JSON Inventory folder.

The bundled build dependencies have their own licenses. Qt is distributed under its applicable terms and LLVM uses the Apache 2.0 license with LLVM exceptions. See [Qt licensing](https://doc.qt.io/qt-6/licensing.html), [LLVM's license](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.6/llvm/LICENSE.TXT), and the notices in `licenses`.
