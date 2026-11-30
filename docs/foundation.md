# FlowLang Foundation

## Components

- **Document** defines the editor-independent C++ source model. Blocks, sheets, and projects have stable IDs. The storage adapter uses versioned JSON, ordered block arrays, and Qt's atomic save API. The `.project` file lists its `.flow` sheets in initialization order. Each sheet lists its root blocks. An event's `actions` array stores actions followed by sub-events. Sheets with additional conditions use version 2 and store those comparisons in the event's `conditions` array. Typed blocks and expanded declarations use version 3. The current reader opens all three versions.
- **Compiler** builds typed statements from source documents and returns diagnostics with document and block IDs. Run and Publish use the same LLVM IR lowering and optimizations. Publish emits a native object, then invokes Clang with structured arguments to link the object against the runtime.
- **Execution host** receives source documents as JSON on standard input and runs ORC-generated code in a child process. The host sends application output on standard output and structured compiler diagnostics on standard error.
- **Runtime** initializes BDWGC and uses collector-managed atomic buffers for UTF-8 string output. Published programs link the runtime and collector archives directly.
- **Studio** edits the document model through undoable operations and uses Qt dock widgets for the working panels. Theme and workspace layout are saved in application settings.

## Pinned dependencies

| Dependency | Official release | Licensing |
| --- | --- | --- |
| Qt Widgets | [6.12.1](https://www.qt.io/blog/qt-6.12.1-released) | [Qt licensing options](https://doc.qt.io/qt-6/licensing.html) |
| LLVM and Clang | [23.1.6](https://github.com/llvm/llvm-project/releases/tag/llvmorg-23.1.6) | [Apache 2.0 with LLVM exceptions](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.6/llvm/LICENSE.TXT) |
| BDWGC | [8.2.12](https://github.com/bdwgc/bdwgc/releases/tag/v8.2.12) | [MIT-style license](https://github.com/bdwgc/bdwgc/blob/v8.2.12/README.md#copyright) |

Use the newest official final release of each dependency. Update the exact CMake pins and the BDWGC archive digest together with the dependency inventory, then verify the editor, JIT, and native publishing workflow.

## Verification

The automated workflow creates and reopens a project through Qt controls, edits and saves visual source, exercises undo and redo, switches to Light and checks that the preference survives reopening Studio, runs the source through LLVM, edits it and reruns it, and publishes and independently executes the resulting binary. The suite also checks serialization, atomic replacement, malformed documents, type errors, ordered assignments, and nested conditions. It moves and undoes a comment, filters the categorized library, picks a typed method argument, and verifies the Event Workshop output through Run and an independent published executable.

The native runtime also implements the Text, Math, File, Path, and JSON calls with one C ABI shared by Run and Publish. Studio gets the built-in signatures from the same catalog the compiler uses. JSON Inventory verifies typed arguments, branch chains, data validation, and the report written from a standalone build. The loop workflow moves an action after a nested event, composes an expression inline, and checks ascending and descending counted loops.

Debug builds add source checkpoints to the LLVM JIT module. The execution host keeps the FlowLang call stack and reports a snapshot when a breakpoint or stepping command pauses the program. Studio sends control messages over the runner's input and keeps debugger messages separate from application output. Run and Publish use the regular code path. The debugger workflow steps from the inventory sheet into two nested functions in the report sheet, inspects caller and callee data, and then checks the report.
