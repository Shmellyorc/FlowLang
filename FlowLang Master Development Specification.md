# FlowLang — Master Development Specification

## 1. Project mission

Create FlowLang, a modern, general-purpose, statically typed, natively compiled visual programming language and its accompanying development environment, FlowLang Studio.

FlowLang is heavily inspired by Construct 3's event-sheet programming interface, particularly its conditions, actions, sub-events, comments, global variables, local variables, functions and organizational groups.

FlowLang is NOT a game engine.

It is a general-purpose programming language capable of developing native desktop applications, games, servers, networking applications, command-line applications, libraries, utilities and other software.

The visual programming representation is the actual source language. Do not transpile visual source into C++, C, Rust, JavaScript or another high-level programming language.

The objective is to provide the capabilities and performance of a conventional native programming language while removing the requirement to manually write structural programming syntax.

This is an independent project. Do not depend on VOID Language, VOID Engine, Construct or another programming language runtime.

## 2. Technology stack

Use the following architecture:

- C++23 for compiler, runtime and editor implementation.
- Qt Widgets for the native desktop development environment. [Qt 6.12.1 release](https://www.qt.io/blog/qt-6.12.1-released)
- LLVM for intermediate representation, optimization, JIT execution and native AOT compilation. [LLVM 23.1.6 release](https://github.com/llvm/llvm-project/releases/tag/llvmorg-23.1.6)
- LLVM ORC for JIT compilation.
- Boehm-Demers-Weiser GC (BDWGC) for managed memory. [BDWGC 8.2.12 release](https://github.com/bdwgc/bdwgc/releases/tag/v8.2.12)
- Clang's library APIs for native C header parsing and binding generation.
- CMake for internal project build configuration.
- Ninja for internal development builds where appropriate.
- Git for source control.

Primary supported platforms:

- Windows on x86-64 and ARM64.
- Linux on x86-64 and ARM64.
- macOS on x86-64 (Intel) and ARM64 (Apple Silicon).

Establish portable architecture from the beginning.

Use stable, mutually compatible upstream dependencies. Pin dependency versions and document their licenses.

LLVM, Boehm-Demers-Weiser GC and Qt must each use the latest official stable upstream release. The releases linked above are the initial version pins. Update each pin when a newer stable release becomes available. Only final releases qualify. Exclude alphas, betas, release candidates, test builds and development builds. Keeping these dependencies current reduces time spent investigating issues tied to outdated versions and APIs.

Do not develop a custom garbage collector, compiler backend, GUI framework or native linker when an established implementation satisfies the requirements.

## 3. Application-first development workflow

This is a mandatory architectural requirement.

FlowLang Studio must provide every normal development operation directly through its graphical interface.

The user must never be required to open a terminal to create, configure, build, run, debug or publish a FlowLang application.

Provide integrated graphical workflows for:

- Creating projects.
- Opening projects.
- Saving projects.
- Creating source files.
- Creating type sheets.
- Creating modules.
- Managing dependencies.
- Importing native libraries.
- Configuring compilation.
- Running applications.
- Debugging applications.
- Profiling applications.
- Publishing executables.
- Publishing libraries.
- Managing project assets and resources.
- Installing and updating packages.
- Creating reusable packages.
- Exporting projects.
- Configuring target platforms.

Do not design the IDE as a frontend that constructs shell commands and invokes a FlowLang executable.

Instead, implement reusable compiler, runtime, package manager, debugger and publishing APIs that FlowLang Studio can invoke directly.

The build system, compiler and package management infrastructure must be usable without spawning a terminal.

Where an external system component or toolchain is technically required, manage its invocation internally using structured arguments and captured diagnostics. Do not expose mandatory command-line workflows to the user.

An optional command-line interface may be introduced later for automation, but it is not the primary product and must never be required by FlowLang Studio.

The Output panel is for displaying build information, diagnostics and application output. It is not a mandatory command-entry terminal.

Applications that require interactive console input must support it through an appropriate application console or terminal session.

## 4. FlowLang Studio visual design

Use this FlowLang Studio reference image for the default Dark theme and the layout shared by both themes.

![FlowLang Studio in the Dark theme, with a project tree, a tabbed event sheet, a properties inspector and a bottom output dock](references/flowlang-studio-dark.png)

![FlowLang Studio in the Light theme, showing the same event sheet and tools](references/flowlang-studio-light.png)

Preserve the compact spacing, desktop styling and event-sheet layout.

Do not replace the reference design with a web dashboard, node graph, oversized cards or Scratch-style interlocking blocks.

Use Qt Widgets and native desktop controls.

### Main window layout

Top:

- Application menu.
- New project.
- Open project.
- Save.
- Save all.
- Undo.
- Redo.
- Run.
- Debug.
- Build.
- Publish.
- Target platform selection.
- Application settings.

Left dock:

- Project Explorer.

Center:

- Tabbed visual source editors.
- Conditions and actions.
- Type declaration sheets.
- Module declaration sheets.

Right dock:

- Properties tab.
- Block Library tab.

Bottom dock:

- Output.
- Debug.
- Watch.
- Problems.
- Profiler.

Status bar:

- Application state.
- Build status.
- Selected source location.
- Target platform.
- FlowLang version.

### Docking system

Use Qt's docking infrastructure.

Support:

- Tabbed docking.
- Split docking.
- Floating panels.
- Multiple monitors.
- Resizable panels.
- Hideable panels.
- Collapsible panels where appropriate.
- Persistent workspace layouts.
- Reset workspace layout.
- Saved panel visibility.

Properties and Block Library share the right dock by default. Developers must also be able to display both simultaneously through split docking.

### Themes

Provide built-in Dark and Light themes. Default to Dark and let users switch themes in application settings without restarting FlowLang Studio. Save the selection as an application preference and restore it at startup.

Apply the selected theme throughout the application, including native controls, docks, editor sheets, expression editors and debugger views. Use legible text, hierarchy guides, selection highlights and diagnostic indicators in both themes. Give each theme its own palette while keeping block categories recognizable by their colors and icons.

## 5. Visual source programming model

Use a Construct-style event-sheet editor. Each event row pairs its conditions with the actions they guard.

Keep global declarations in a section at the top of each sheet, above comments and events. Insert new globals into that section automatically. Display the declarations consecutively with a globe icon on each row. Allow event-local declarations as actions. Expose block and action removal from the event-sheet context menu and allow the Delete key to remove the selected block while the sheet has focus.

The fundamental source representation consists of:

- Conditions on the left.
- Actions on the right.
- Nested sub-events.
- Event numbers.
- Scope indentation.
- Visual hierarchy guides.
- Collapsible declarations.
- Inline comments.
- Global and local variable blocks.

Do not use connected nodes or require programmers to draw wires between blocks.

Programs are read from top to bottom within their applicable execution scopes.

An event containing multiple conditions uses logical AND by default.

Explicit OR condition groups must be supported.

Actions execute in their displayed order.

Sub-events execute after the parent event's actions, subject to their conditions.

Conditions are evaluated when execution reaches them. They must not automatically execute every frame as they would in a game engine.

Loops, functions and explicitly triggered events have defined execution semantics.

The compiler must enforce these semantics consistently across JIT and AOT execution.

### Visual block types

Implement support for:

- Import.
- Comment.
- Section.
- Group.
- Global variable.
- Local variable.
- Constant.
- Condition.
- Action.
- Event.
- Sub-event.
- Function.
- Method.
- Constructor.
- Destructor or explicit disposal declaration.
- Property.
- Struct.
- Value struct.
- Enum.
- Interface.
- Module.
- Loop.
- Return.
- Break.
- Continue.
- Error handling.
- Async operations.

Use consistent icons and restrained category colors.

Use the reference image’s yellow comment rows in both themes and adjust the background and text colors for legibility in each palette.

### Editing operations

Support:

- Single selection.
- Multiple selection.
- Drag-and-drop reordering.
- Drag-and-drop nesting.
- Moving blocks between compatible scopes.
- Copy.
- Cut.
- Paste.
- Duplicate.
- Delete.
- Disable and enable.
- Collapse and expand.
- Context menus.
- Keyboard shortcuts.
- Undo and redo.
- Search and replace.
- Rename symbol.
- Find references.
- Go to declaration.
- Find next and previous.
- Breakpoint placement.
- Inline compiler diagnostics.

Editing operations must preserve structural validity.

Invalid operations should be prevented or clearly diagnosed.

All document mutations must participate in a consistent undo/redo transaction system.

## 6. Expression system

Visual programming must not prevent developers from writing concise expressions.

Support typed expressions such as:

- damage * (1.0 + modifier)
- player.health >= 100
- Math.sqrt(x * x + y * y)
- inventory.items[index]
- player.position.x
- Console.read_line()
- Vector2(10.0, 20.0)

Implement a proper expression parser and semantic analyzer.

Support:

- Arithmetic operators.
- Comparison operators.
- Logical operators.
- Bitwise operators.
- Unary operators.
- Assignment operators where applicable.
- Member access.
- Indexing.
- Function calls.
- Method calls.
- Constructor calls.
- Type conversion.
- String interpolation.
- Conditional expressions.
- Generic type expressions.
- Optional value expressions.

Expression fields must provide:

- Syntax highlighting.
- Autocomplete.
- Type inference.
- Parameter hints.
- Signature help.
- Hover documentation.
- Inline validation.
- Automatic completion of paired delimiters.
- Searchable symbol selection.

Expressions are a native part of FlowLang. They are not embedded C++, JavaScript or another language.

## 7. Source file formats

Use the following file extensions:

| Extension | Purpose |
|---|---|
| .flow | General application programming sheets |
| .types | Type declaration sheets |
| .module | Module and reusable library declarations |
| .project | Project configuration |

These are structured source documents, not generated programming-language text.

Choose a deterministic, versioned, human-readable serialization format suitable for Git and automated tools.

Requirements:

- Stable document identifiers.
- Stable block identifiers.
- Stable symbol identifiers.
- Deterministic serialization.
- Readable version-control differences.
- Schema versioning.
- Backward-compatible migration infrastructure.
- Preservation of comments and organizational sections.
- Preservation of source locations.
- Atomic saving.
- Recovery from interrupted saves.
- Validation when loading malformed documents.

Do not treat Qt widgets or editor-specific data structures as the canonical source representation.

The editor, compiler and other tooling must operate on a shared, independently testable document model.

Persist semantic source information separately from transient editor state where appropriate.

## 8. Flow sheets

A .flow file is a general programming source sheet.

It can contain:

- Imports.
- Global variables.
- Constants.
- Functions.
- Event declarations.
- Event subscriptions.
- Application entry points.
- Comments.
- Groups.
- Sections.

A project may contain multiple .flow files.

Support references and calls between files.

Functions may coexist with other declarations within a source sheet.

Do not require a separate source file for every function.

Provide a visual application entry point named On Application Start.

There must be one unambiguous application entry point per executable target.

## 9. Strong static type system

Implement strong static typing with local type inference.

Primitive types:

- bool
- char
- string
- i8
- i16
- i32
- i64
- u8
- u16
- u32
- u64
- f32
- f64
- void

Composite types:

- Arrays.
- Fixed-size arrays.
- Lists.
- Dictionaries.
- Sets.
- Tuples.
- Optional types.
- Result types.
- Structs.
- Value structs.
- Enums.
- Interfaces.
- Function types.
- Generic types.

Native interoperability types:

- Native pointers.
- Opaque native handles.
- C-compatible values.
- Native function pointers.

Implement predictable numeric conversion rules.

Do not silently introduce unsafe narrowing conversions.

Provide type-aware diagnostics and editor assistance.

Uninitialized variables, invalid references and incompatible assignments must be diagnosed.

## 10. Variables and constants

Support:

- Global variables.
- Module-level variables.
- Function-local variables.
- Event-local variables.
- Loop-local variables.
- Parameters.
- Instance fields.
- Static fields.
- Constants.
- Read-only variables.
- Explicit type declarations.
- Inferred type declarations.
- Default initializers.

Variables should appear as recognizable visual declaration blocks.

For example:

Global i32 counter = 0

Local f32 damage = 100.0

Constant f32 pi = 3.14159265

The Block Library must provide variable-related operations:

- Get variable.
- Set variable.
- Increase variable.
- Decrease variable.
- Multiply variable.
- Divide variable.
- Toggle boolean.
- Reset variable.

Only expose operations appropriate to the selected type.

Implement predictable lexical scope and initialization ordering.

Global variables should belong to a defined module namespace rather than implicitly polluting every module.

## 11. Type declaration sheets

A .types file is a complete type declaration sheet, not an individual type file.

A single .types file may contain multiple:

- Structs.
- Value structs.
- Enums.
- Interfaces.
- Comments.
- Organizational sections.

For example, geometry.types may contain:

- Value struct Vector2.
- Value struct Vector3.
- Value struct Rectangle.
- Value struct Color.
- Struct Transform.
- Enum Direction.

Allow optional collapsible sections to organize large type sheets.

Sections are organizational and must not implicitly change namespaces, visibility or execution semantics.

Types, field sections, constructors, properties and methods must be independently collapsible.

All type methods use the same condition/action programming interface as ordinary .flow files.

Do not create a separate textual language for methods.

## 12. Structs

Regular structs are managed reference types.

They support:

- Public fields.
- Private fields.
- Static fields.
- Constants.
- Read-only fields.
- Default field values.
- Instance methods.
- Static methods.
- Constructors.
- Properties.
- Getters.
- Setters.
- Method overloading.
- Operator overloading.
- Generic parameters.
- Interface implementation.
- Inheritance.
- Virtual methods.
- Method overriding.
- Explicit mutation semantics.

Regular structs have reference identity.

Assigning a regular struct variable to another variable copies its reference, not the entire object.

Instances are managed through Boehm GC.

Use the self keyword to access the current instance.

Support explicit resource disposal independently of garbage collection.

## 13. Value structs

Value structs use value semantics.

They support:

- Fields.
- Constructors.
- Instance methods.
- Static methods.
- Properties.
- Getters.
- Setters.
- Operator overloading.
- Method overloading.
- Generic parameters.
- Interface implementation.
- Read-only fields.
- Explicit mutating methods.

Assignment copies the value.

Value structs must support efficient inline storage.

Use stack storage, inline object fields, contiguous array storage or registers where appropriate.

A Vector2 containing two f32 fields should have an ordinary native representation of eight bytes when no additional alignment requirement applies.

Do not introduce a hidden managed allocation for every value struct.

A value struct may contain managed references. Such references must remain visible to the garbage collector whenever the value is reachable.

Support efficient passing by reference when explicitly requested.

Value structs should favor composition rather than implementation inheritance.

Clearly define the difference between mutating a value struct and mutating the object referenced by a regular struct.

## 14. Enums and interfaces

Enums support:

- Explicit underlying integer types.
- Explicit values.
- Automatically assigned values.
- Flags where appropriate.
- Type-safe comparisons.
- Conversion with validation.
- Editor autocomplete.

Interfaces support:

- Method contracts.
- Property contracts.
- Generic parameters.
- Implementation validation.
- Dynamic dispatch where required.

Avoid unnecessary boxing of value structs when invoking interface implementations. Optimize statically known calls where possible.

## 15. Functions and methods

Functions and methods support:

- Typed parameters.
- Optional parameters.
- Default arguments.
- Return types.
- Multiple return values through tuples.
- Recursion.
- Overloading.
- Generic parameters.
- Local variables.
- Nested conditions.
- Loops.
- Early returns.
- Public and private visibility.
- Instance methods.
- Static methods.
- Mutating and non-mutating methods.

Each declaration exposes editable properties and a visual body.

Methods belonging to a struct or value struct must automatically become available in the Block Library.

Function declarations and signatures must be indexed by the semantic analysis system.

## 16. Control flow

Support:

- If.
- Else if.
- Else.
- Logical AND condition groups.
- Logical OR condition groups.
- Negated conditions.
- Nested conditions.
- Switch or match.
- For.
- For each.
- While.
- Do while.
- Break.
- Continue.
- Return.
- Early exit.
- Unconditional action blocks.

Provide explicit, predictable execution order.

There must be no implicit game-engine update loop.

A developer who wants continuously executing code must explicitly create a loop, timer, event subscription or other appropriate operation.

Validate unreachable statements and invalid control-flow targets.

## 17. Events

Provide an explicit general-purpose event system.

Support:

- Event declaration.
- Event parameters.
- Event emission.
- Subscription.
- Unsubscription.
- Application startup events.
- Module initialization events.
- Module shutdown events.
- Custom application events.
- Native callback integration.

Default synchronous event delivery must have documented ordering.

Async delivery must be explicitly requested.

Avoid hidden event processing loops unless the application explicitly uses an appropriate event-dispatching facility.

## 18. Garbage collection

Use upstream Boehm-Demers-Weiser GC.

Do not implement a custom tracing collector, generational collector or reference-counting system.

The purpose of selecting BDWGC is to reduce implementation complexity and avoid spending development time researching garbage collection.

Integrate:

- Runtime initialization.
- Managed allocation.
- Atomic allocation for data containing no managed references.
- Thread registration.
- Global and static roots.
- JIT-managed roots.
- Native interoperability roots.
- Safe runtime shutdown.

Regular structs, strings, dynamic collections and closures should use managed memory where appropriate.

Primitive values and numeric value structs should not require managed allocation.

Use atomic allocations for strings, raw binary buffers and pointer-free storage when valid.

Memory containing managed references must be scanned or explicitly rooted.

Native allocations that retain managed references must use a supported rooting mechanism.

Ensure LLVM optimization and JIT execution do not hide live managed references from the collector. Establish and test a correct root-preservation strategy.

Do not assume that using GC_malloc alone constitutes a complete and correct compiler integration.

Expose a small optional GC diagnostics API providing:

- Heap size.
- Allocation statistics.
- Collection count.
- Explicit collection requests.
- Available collector statistics.

The profiler may display these metrics.

Do not promise deterministic collection or guaranteed pause times. Boehm is a conservative, non-moving collector.

Use established BDWGC configuration and upstream behavior. Avoid custom modifications unless an independently reproduced defect makes them necessary.

## 19. Native resource management

Garbage collection manages memory. It must not be responsible for timely release of external resources.

Provide explicit disposal and scoped cleanup mechanisms for:

- Files.
- Sockets.
- Native windows.
- Graphics resources.
- Textures.
- Audio resources.
- Database connections.
- Native handles.
- Locks.
- External allocations.

Scoped cleanup must execute on normal scope exit and supported exceptional exits.

Define ownership rules for imported native functions.

Prevent double disposal wherever practical.

Provide clear diagnostics for invalid resource operations.

GC finalization may be available as a fallback where appropriate, but must not replace explicit deterministic resource cleanup.

## 20. Modules

Modules are FlowLang's reusable library system.

There are three categories:

1. Standard library modules.
2. Developer-created modules.
3. External native library modules.

From the programmer's perspective, all categories should integrate consistently into the language and editor.

A .module file may contain:

- Module identity.
- Public and private functions.
- Module-level variables.
- Constants.
- Structs.
- Value structs.
- Enums.
- Interfaces.
- Events.
- Initialization blocks.
- Shutdown blocks.
- Imports.
- References to .flow files.
- References to .types files.

A module may be self-contained or contain multiple source documents.

Support:

- Namespaces.
- Import aliases.
- Public exports.
- Private implementation details.
- Dependency resolution.
- Versioning.
- Module initialization ordering.
- Circular dependency diagnostics.
- Reusable library publishing.

Imported modules automatically contribute their accessible declarations to the semantic index and Block Library.

## 21. Native C interoperability

FlowLang must be capable of integrating existing native C libraries.

Examples:

- raylib.
- SDL.
- SQLite.
- libcurl.
- zlib.
- Native operating system libraries.

Use Clang library APIs to parse C headers and generate native module bindings.

The native library importer must be integrated directly into FlowLang Studio.

Provide a graphical wizard supporting:

- Selecting C header files.
- Selecting library binaries or supported library sources.
- Configuring include paths.
- Configuring preprocessor definitions.
- Selecting target platforms.
- Previewing discovered functions.
- Previewing discovered structs and enums.
- Selecting exported declarations.
- Editing binding metadata.
- Assigning Block Library categories.
- Generating a reusable module.

Support:

- C primitive types.
- C structs.
- C enums.
- C constants.
- C function calls.
- Native pointers.
- Opaque handles.
- Function pointers.
- Callbacks.
- Static libraries.
- Dynamic libraries.
- Target-specific ABI information.

Handle struct layout, alignment and calling conventions correctly.

Do not assume that all C macros can be translated into executable functions.

Complex pointers, callbacks, memory ownership and unsupported declarations must receive explicit binding metadata or clear diagnostics.

Generate native calls directly through the compiler.

Do not require Python scripts, manual binding generators or terminal commands.

## 22. Package management

Implement a native package manager exposed through FlowLang Studio.

Provide a dedicated package management window.

Support:

- Browse available packages.
- Search packages.
- View documentation.
- Install.
- Update.
- Remove.
- Select versions.
- Resolve dependencies.
- Import local packages.
- Import Git-hosted packages.
- Create packages.
- Export packages.
- Publish packages through supported repositories when implemented.
- Display package licenses.
- Display supported platforms.
- Display native dependency requirements.

Use package manifests and dependency lockfiles.

Support deterministic dependency resolution and reproducible package acquisition.

Validate archive extraction and package paths.

Do not execute arbitrary package installation scripts without an explicit and understandable trust decision.

Native packages must have a defined approval mechanism.

Do not introduce a remote package registry service as a prerequisite for local development.

Local packages and direct package imports must work independently.

## 23. Block Library

The Block Library is a dynamic, searchable programming toolbox.

It must not contain a fixed hardcoded list of every supported library function.

Populate it from:

- Language-defined operations.
- Standard library metadata.
- Semantic type information.
- User-defined functions.
- Struct methods.
- Value struct methods.
- Imported modules.
- Native library bindings.

Default categories:

- Variables.
- Constants.
- Conditions.
- Loops.
- Functions.
- Types.
- Structs.
- Value structs.
- Collections.
- Events.
- Error handling.
- Async and threading.
- Memory.
- Standard library.
- Imported modules.

Modules can define their own organizational categories.

For example, raylib may expose:

- Window.
- Drawing.
- Input.
- Textures.
- Audio.
- Models.
- Collision.
- Types.
- Constants.

Support:

- Search.
- Expand and collapse.
- Favorites.
- Recently used blocks.
- Drag-and-drop insertion.
- Double-click insertion.
- Keyboard navigation.
- Context-aware filtering.
- Tooltips.
- Documentation.
- Parameter descriptions.
- Return type information.
- Icons.
- Configurable categories.

Distinguish between:

- Conditions.
- Actions.
- Expressions.
- Declarations.

For example, a function returning bool may be usable in a condition, while a function returning a numeric value may be available in expression fields.

Prevent inserting operations into incompatible locations.

User-created functions and methods must appear automatically without manually registering them.

## 24. Properties panel

Selecting any visual source element must populate the Properties panel.

The panel is context-sensitive.

For variable declarations:

- Name.
- Type.
- Initial value.
- Visibility.
- Read-only state.
- Constant state.
- Inferred type.

For conditions:

- Left expression.
- Operator.
- Right expression.
- Negation.
- Enabled state.
- Breakpoint.

For actions:

- Target.
- Function or operation.
- Arguments.
- Return destination where applicable.
- Enabled state.
- Breakpoint.

For functions and methods:

- Name.
- Parameters.
- Return type.
- Visibility.
- Generic parameters.
- Static or instance state.
- Async state.
- Mutation behavior.
- Virtual or override state where applicable.

For types:

- Name.
- Visibility.
- Generic parameters.
- Implemented interfaces.
- Base type where applicable.

For comments and sections:

- Text.
- Name.
- Color.
- Collapsed state where appropriate.

Property changes must immediately update the canonical source model.

Provide live validation and undo/redo.

Do not introduce arbitrary metadata fields that have no useful programming or organizational purpose.

Double-click editing through context-appropriate dialogs must also remain available, preserving the Construct-inspired workflow.

## 25. Standard library

Establish a consistent standard library architecture.

Initial modules:

- Console.
- Math.
- String.
- Collections.
- IO.
- Path.
- Time.
- Random.
- JSON.
- Encoding.
- Binary.
- System.
- Process.
- Memory.
- GC.

Subsequent modules:

- Network.
- HTTP.
- TLS.
- Threading.
- Async.
- Synchronization.
- Compression.
- Cryptography.
- Logging.

Use mature existing libraries for complex functionality where appropriate.

Do not invent cryptographic implementations or networking protocols unnecessarily.

Standard library functions must automatically appear in the Block Library with documentation and parameter metadata.

Maintain separation between portable APIs and platform-specific implementations.

## 26. Async programming and multithreading

Design the runtime and type system to accommodate asynchronous and parallel programming.

Support:

- Async functions.
- Await.
- Tasks.
- Task completion.
- Cancellation.
- Delays.
- Thread creation.
- Thread joining.
- Mutexes.
- Atomic operations.
- Channels.
- Synchronization primitives.

Define scheduling and exception propagation semantics.

Ensure managed threads correctly integrate with BDWGC.

Avoid building a complex custom scheduler prematurely. Use established components where practical.

Do not sacrifice the correctness of the initial synchronous runtime to introduce incomplete concurrency features.

## 27. Error handling

Provide a consistent error-handling model.

Support:

- Compile-time diagnostics.
- Result types.
- Optional values.
- Explicit failure handling.
- Try and catch where supported.
- Throw.
- Scoped cleanup.
- Runtime assertions.
- Native error conversion.

Define the relationship between Result-based failure handling and exceptions.

Do not silently swallow failures.

Compiler diagnostics must include:

- Diagnostic identifier.
- Severity.
- Source document.
- Block identifier.
- Expression location where applicable.
- Human-readable explanation.
- Related source locations.
- Suggested corrections where reliable.

Diagnostics must navigate directly to the relevant visual block when selected in the Problems panel.

## 28. Compiler architecture

Separate the compiler from FlowLang Studio's Qt implementation.

Suggested architecture:

Visual source document
    → Validated source model
    → Abstract syntax representation
    → Symbol resolution
    → Semantic analysis
    → Type checking
    → Typed intermediate representation
    → LLVM lowering
    → LLVM optimization
    → JIT or AOT code generation

The compiler must be independently testable without the editor.

Use a common semantic frontend for JIT and AOT compilation.

Do not maintain two independent language implementations.

Support:

- Cross-file symbol resolution.
- Module dependency graphs.
- Type inference.
- Generic specialization.
- Control-flow analysis.
- Definite initialization analysis.
- Source mapping.
- Debug information.
- Native ABI lowering.
- Optimization levels.
- Incremental compilation infrastructure.
- Build artifact caching.
- Deterministic compilation where supported.

Compiler errors must be returned as structured diagnostics, not solely terminal text.

## 29. JIT execution

Use LLVM ORC for JIT execution.

Support:

- Run from the editor.
- Stop execution.
- Restart execution.
- Captured application output.
- Application input where appropriate.
- Runtime diagnostics.
- Debugging infrastructure.
- Safe process isolation.

Do not execute untrusted user applications directly inside the main IDE process.

Use an appropriate isolated execution host communicating with FlowLang Studio through structured IPC.

A crash in a FlowLang application must not terminate FlowLang Studio.

The execution host may use JIT compilation internally.

The user must not need to invoke it manually.

## 30. AOT compilation and publishing

Use LLVM native code generation and established native linker infrastructure.

Provide graphical publishing options.

Support:

- Native executables.
- Dynamic libraries.
- Static libraries where applicable.
- Debug builds.
- Release builds.
- Optimized builds.
- Symbol stripping.
- Separate debug information.
- Target architecture selection.
- Embedded resources.
- Application icons.
- Application metadata.
- Runtime dependency management.
- Relocatable distribution.
- Publishing to a selected directory.
- Packaging published output.

Integrate native toolchain and linker operations internally.

The user must never need to configure linker commands manually for ordinary publishing.

Published applications must not depend on FlowLang Studio being installed.

Distribute required runtime components according to their applicable licenses.

Aim for self-contained distribution where technically and legally possible.

Cross-compilation requires an appropriate target SDK and native dependencies. Do not advertise unsupported targets as functional.

## 31. Debugger

Provide an integrated visual debugger.

Support:

- Breakpoints on visual blocks.
- Conditional breakpoints.
- Pause.
- Resume.
- Stop.
- Restart.
- Step into.
- Step over.
- Step out.
- Call stack.
- Local variables.
- Global variables.
- Struct field inspection.
- Collection inspection.
- Watches.
- Exception reporting.

Map native execution locations back to visual source block identifiers.

Highlight the currently executing block.

Use established debugging infrastructure where appropriate.

Do not require the programmer to interact with GDB, LLDB or another debugger through terminal commands.

The debugger must be integrated through structured APIs or protocols.

## 32. Profiler

Provide an integrated profiling panel.

Initial profiling features:

- Function execution time.
- Function call count.
- Total execution time.
- Self execution time.
- Memory allocation statistics.
- Garbage collection statistics.
- Runtime memory usage.
- Application execution duration.

Subsequent profiling features:

- Call hierarchy.
- Flame graphs.
- Sampling profiler integration.
- Thread activity.
- Allocation attribution.
- Frame timing for applications that explicitly expose frame boundaries.

The profiler must not assume applications are games.

Clearly distinguish measured statistics from estimated or unavailable metrics.

## 33. Editor intelligence

Create a shared semantic service used by the compiler and editor.

Provide:

- Autocomplete.
- Signature help.
- Hover documentation.
- Go to declaration.
- Find references.
- Rename symbol.
- Type inspection.
- Context-aware Block Library population.
- Expression validation.
- Import suggestions.
- Unused variable diagnostics.
- Unused import diagnostics.
- Navigation across source files.
- Navigation across modules.

The editor must remain responsive during semantic analysis.

Use background workers within the application where appropriate.

Cancel outdated analysis jobs when documents change.

Do not build a separate LSP server as a prerequisite for FlowLang Studio. The application can call the semantic service directly.

External tooling support may be introduced later.

## 34. Project Explorer

Provide a flexible project tree.

Display:

- Source sheets.
- Type sheets.
- Module sheets.
- User-created folders.
- Dependencies.
- Standard library modules.
- Assets.
- Resources.
- Project configuration.

Support:

- Create files and folders.
- Rename.
- Move.
- Delete with confirmation.
- Duplicate.
- Open.
- Reveal in file manager.
- Find references.
- Import files.
- Drag-and-drop organization.
- Context menus.

Do not enforce one file per type or function.

Do not require developers to organize projects according to a rigid folder hierarchy.

## 35. Assets and resources

Although FlowLang is not a game engine, general-purpose applications require resource management.

Support:

- Importing files.
- Organizing resource directories.
- Embedding binary resources.
- Reading embedded resources through a runtime API.
- Packaging external resources.
- Configuring whether resources are embedded or copied during publishing.

Examples:

- Images.
- Fonts.
- Audio.
- JSON.
- Text documents.
- Binary data.

Do not introduce game-specific asset semantics into the core language.

## 36. Performance objectives

Prioritize:

- Efficient native machine code.
- Minimal managed allocations.
- Inline value struct storage.
- Contiguous collection storage.
- Efficient function calls.
- LLVM optimization.
- Responsive editor interaction.
- Fast incremental semantic analysis.
- Fast repeated builds.
- Efficient document serialization.
- Low startup overhead.

Do not prematurely implement complicated optimization systems before correctness is established.

Use measured benchmarks to guide optimization.

Maintain benchmarks for:

- Numeric loops.
- Function calls.
- Value struct operations.
- Managed allocations.
- String processing.
- Collections.
- Native interoperability.
- Application startup.
- Compilation time.
- Editor responsiveness.

Record actual results.

Do not invent performance claims or promise that FlowLang is faster than established languages without evidence.

## 37. Repository architecture

Establish a clean modular repository structure.

Suggested directories:

- studio/ — Qt application and editor UI.
- document/ — Canonical visual source model.
- compiler/ — Parsing, semantics, IR and LLVM backend.
- runtime/ — Application runtime and GC integration.
- stdlib/ — Standard library.
- native/ — Native binding generation and interoperability.
- packages/ — Package management.
- execution/ — Isolated application execution host.
- debugger/ — Debugger integration.
- profiler/ — Profiling infrastructure.
- publishing/ — Native application publishing.
- tests/ — Automated tests.
- benchmarks/ — Performance measurements.
- examples/ — Real FlowLang applications.
- docs/ — Architecture and language documentation.
- third_party/ — Managed third-party dependencies where appropriate.
- cmake/ — Internal build infrastructure.

This is a suggested separation. Adjust physical structure when justified by actual implementation requirements.

Maintain clear dependency boundaries.

Do not allow Qt-specific classes to leak into the compiler's core language representation.

## 38. Testing requirements

Implement automated testing from the beginning.

Test:

- Source document serialization.
- Document loading.
- Block insertion.
- Block deletion.
- Block movement.
- Undo and redo.
- Scope rules.
- Expression parsing.
- Type checking.
- Symbol resolution.
- Module imports.
- Struct semantics.
- Value struct copy semantics.
- Method calls.
- Control flow.
- GC integration.
- Native interoperability.
- JIT execution.
- AOT execution.
- Runtime failure handling.
- Resource cleanup.
- Package resolution.
- Publishing.
- Editor document synchronization.

Use sanitizers where supported.

Test GC integration in optimized and unoptimized builds.

Include stress tests for managed references stored in globals, value structs, native callbacks, collections and multiple threads as those features become available.

Maintain negative tests for invalid programs.

Add regression tests when defects are corrected.

Ensure examples execute through the real compiler and runtime. Do not use simulated execution to claim language functionality.

## 39. Initial example applications

Provide real executable examples demonstrating:

1. Hello World.
2. Calculator.
3. Variables and conditions.
4. Nested loops.
5. Functions and return values.
6. Struct methods.
7. Value struct mathematics.
8. Enum-based logic.
9. Module imports.
10. File reading and writing.
11. Collections.
12. JSON processing.
13. Native raylib window.
14. SQLite database interaction.
15. HTTP client.
16. Async application.
17. Native application publishing.

Implement examples progressively as their required language features become available.

Every example must use actual FlowLang source documents.

## 40. Development milestones

### Milestone 1 — Foundation and editor shell

- Establish repository architecture.
- Configure dependencies and internal build system.
- Establish Qt application.
- Recreate the supplied editor design.
- Implement docking.
- Implement project creation and opening.
- Implement tabbed source documents.
- Implement Properties and Block Library docks.
- Establish canonical document model.
- Implement versioned source serialization.
- Implement basic source editing and undo/redo.

### Milestone 2 — Visual programming foundation

- Implement comments and sections.
- Implement global and local declarations.
- Implement conditions and actions.
- Implement nested sub-events.
- Implement functions.
- Implement expressions.
- Implement drag-and-drop editing.
- Implement context menus.
- Implement editable block properties.
- Establish live semantic diagnostics.

### Milestone 3 — First real native application

- Establish compiler frontend.
- Establish static type checking.
- Establish LLVM lowering.
- Integrate BDWGC.
- Establish isolated execution host.
- Implement Console module.
- Execute real Hello World through the Run button.
- Implement numeric variables, expressions and basic control flow.
- Produce a native executable through the application.

### Milestone 4 — Complete foundational type system

- Structs.
- Value structs.
- Enums.
- Methods.
- Constructors.
- Properties.
- Collections.
- Optional and Result types.
- Type sheets.
- Automatic Block Library integration.

### Milestone 5 — Modules and native interoperability

- Module sheets.
- Import resolution.
- Dependency management.
- Native binding importer.
- Clang integration.
- Package manager.
- Native raylib example.
- Native SQLite example.

### Milestone 6 — Professional programming tools

- Debugger.
- Watches.
- Breakpoints.
- Call stack.
- Profiling.
- Symbol navigation.
- Rename and reference tracking.
- Incremental compilation.
- Build caching.

### Milestone 7 — Expanded runtime and distribution

- Networking.
- HTTP and TLS.
- Async and threading.
- Additional standard library modules.
- Embedded resources.
- Publishing.
- Package export.
- Cross-platform qualification.
- Performance optimization.

These milestones define implementation order, not permission to introduce placeholders and declare incomplete features finished.

## 41. Development rules

- Implement real functionality.
- Do not fake compiler output.
- Do not simulate successful execution.
- Do not hardcode sample program results.
- Do not replace visual compilation with transpilation.
- Do not build a game engine.
- Do not implement a custom GC.
- Do not make the IDE dependent on terminal commands.
- Do not introduce unrelated technologies without justification.
- Do not use mock UI elements as substitutes for implemented functionality.
- Do not expose editor actions that silently do nothing.
- Do not mark untested features as verified.
- Do not sacrifice architecture for a temporary demo.
- Do not make commits or push changes without the project owner's authorization.

Prefer complete vertical slices that connect the editor, document model, compiler and runtime over isolated demonstrations.

Keep the project buildable throughout development.

## 42. Documentation

Maintain:

- Language specification.
- Execution semantics.
- Type system specification.
- Memory management specification.
- Native interoperability specification.
- Source file schema.
- Module system specification.
- Package format specification.
- Compiler architecture.
- Runtime architecture.
- Editor architecture.
- Debugger architecture.
- Development milestone register.
- Known limitations.
- Dependency and license inventory.

Document decisions as they are implemented.

Explicitly distinguish planned functionality from completed functionality.

## 43. Initial assignment

Begin implementing FlowLang.

First inspect the development environment and available dependencies.

Establish the technical architecture and repository structure.

Use the supplied editor mockup as the visual design reference.

Build FlowLang Studio as a real native Qt application.

Implement the initial document model, visual editing infrastructure and compiler integration as a working vertical slice.

The first major acceptance objective is:

1. Launch FlowLang Studio.
2. Create a project entirely through the application.
3. Create a .flow source sheet.
4. Add a yellow comment block.
5. Add a global variable.
6. Add an On Application Start block.
7. Insert a Console Print action from the Block Library.
8. Edit its argument through Properties.
9. Save the source document.
10. Close and reopen the project.
11. Press Run.
12. Compile and execute the actual FlowLang source through LLVM.
13. Display genuine application output.
14. Change the program.
15. Run it again and observe the changed behavior.
16. Press Publish.
17. Produce a real standalone native executable.
18. Execute the published application independently of FlowLang Studio.

No terminal commands should be required from the user throughout this workflow.

Continue implementing the milestones in dependency order as the architecture becomes functional.

At each milestone, report:

- Implemented functionality.
- Architectural decisions.
- Files and components introduced.
- Tests executed.
- Actual test results.
- Known limitations.
- Any deviations from this specification.
- Remaining implementation work.

Do not stop at a static editor mockup.

FlowLang must become a real programming language with a real compiler, real runtime and a fully integrated visual development environment.

The long-term objective is to deliver a professional, general-purpose native programming environment with the usability of Construct's event sheets, the capabilities of a modern statically typed language and the performance benefits of LLVM-generated native machine code.

Begin development.