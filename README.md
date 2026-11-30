# FlowLang Studio

FlowLang Studio is a native Qt editor for FlowLang source sheets. Run compiles the event sheets with LLVM ORC in a separate process. Publish uses the same compiler frontend to produce a native executable.

## Try the editor

Use **File → Open Project** to open the `Hello World.project`, `Conditions.project`, `Event Workshop.project`, `Collections Workshop.project`, or `JSON Inventory.project` file under `examples/`. Press **Run** to see the program's output. Choose a **Publish target**, then use **Publish** to create a native executable.

To make a project, use **New Project** and **New Sheet**. Insert blocks from **Block Library** and edit the selected block in **Properties**. Place **Console.Print**, **Set Global**, and **Compare Values** inside **On Application Start**. Global variables appear first on each sheet. Right-click an event to add a condition, action, or sub-event. Right-click a block or action to delete it, or select it and press Delete. Use **Settings** to switch between Dark and Light.

## Build and test

Studio requires a C++23 toolchain, CMake 3.28 or later, Qt 6.12.1, and the LLVM 23.1.6 SDK including Clang. CMake fetches the verified BDWGC 8.2.12 archive and builds a static collector. Set the two SDK prefixes for your machine before configuring.

~~~sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="/path/to/qt;/path/to/llvm"
cmake --build build
ctest --test-dir build --output-on-failure
~~~

Launch the resulting FlowLang Studio executable under `build/bin` or the macOS application bundle when building on macOS. These commands build Studio itself. FlowLang projects are created, run, and published from the application.

## Implementation status

The editor-to-executable workflow includes project creation and reopening, tabbed sheets, atomic saving, undo and redo, condition and action editing, themes and dock preferences, Run, Build, and native Publish. Native GitHub Actions runs qualify Windows and Linux on x86-64 and ARM64, and macOS on Intel and Apple Silicon. Run the full platform workflow manually when validating a cross-platform change or a new set of downloads.

The searchable Block Library groups actions and declarations by category and lists available project calls for the selected scope. Drag blocks between insertion edges to reorder them. Drop a compatible action, condition, sub-event, or comment onto an event to nest it. Undo restores the previous structure. Global declarations stay at the top of each sheet in consecutive rows.

Event Workshop exercises event-local declarations, arithmetic, typed parameters, functions, instance methods, Repeat, While, and native publishing. Call actions show a separate editable dropdown for each parameter. Options include compatible variables and fields in scope, and each input also accepts a typed expression. In an expression, type a function or method call and use Ctrl+Space to show suggestions for the argument at the cursor.

Supported scalars include signed and unsigned 8-, 16-, 32-, and 64-bit integers, f32, f64, bool, char, and string. Untyped integer literals default to i64 and decimal literals to f64. Literals adopt the required numeric type when one is known. Integer arithmetic wraps to its declared width, and integer division reports zero divisors and overflow. Boolean AND and OR short-circuit. Global initializers can refer to earlier global declarations.

Regular structs are managed references and value structs copy their inline fields. The current constructor syntax takes positional fields, for example `Point(1.25, 2.5)`. Methods use `self` for the receiver. Value-struct methods read their receiver and may return a new value. Local declarations are actions and are visible to later actions and child events.

### Collections and types

Drag an entry from Block Library onto a valid spot in the sheet, or use **Insert Block** or **+ Add action**. On a new project, use **File → New Types Sheet** to create a `.types` sheet. It can define structs, value structs, and enums together. Each struct field and enum member appears on its own row under a collapsible declaration. Struct methods follow the fields and use the regular event editor. Refer to enum members by name, for example `Status.Ready`.

Collections Workshop shows a `List<Item>` of value structs, a fixed-length `Array<i64>`, and a `Dictionary<string, i64>`. Declare them with `List(...)`, `Array(...)`, or `Dictionary(...)` in a field with the matching type. Index arrays and lists from zero and dictionaries by string key. Use `.Count` on any collection or `.ContainsKey("key")` on a dictionary. The Collections category includes append, set, remove, and clear actions where supported. **For Each** binds the current item and optionally its index or key. It iterates over a snapshot so changes to membership inside the loop do not affect its traversal.

In fields declared as `string`, enter plain text directly. A blank initializer displays as `<empty>` on the sheet and starts as an empty string. Use quotes when you want to force literal text that looks like an expression or matches a variable's name.

### Standard library and editor

Open **JSON Inventory** and run it to create `restock.txt` beside `inventory.json`. The sheet checks for the input file, parses its JSON, filters stock levels with **For Each**, and skips invalid rows. It writes the report after the loop. Studio runs relative paths from the project folder. A standalone executable uses its working directory.

In the Block Library and **+ Add action** menu, **Standard Library** groups Console, Collections, Text, Math, Files, Paths, and JSON. Variable and control-flow blocks are listed separately. Each action has editable typed argument choices and an optional result destination. The same functions can be called in expressions with Ctrl+Space completion. Text positions and lengths use UTF-8 bytes. `File.WriteText` replaces the output file after a successful write. JSON uses a vendored copy of yyjson 0.13.0 under the MIT license.

Use `Stack<T>` to push and pop the most recent item, or `Queue<T>` to enqueue and dequeue the oldest item. Both support `.Peek()` and `.Count`. Check the count before removing from an empty collection. `For Each` visits a snapshot in insertion order.

Add **Else If** or **Else** directly after a comparison event to build a branch chain. **For** counts from a start through an inclusive end with a signed, nonzero step. Use **Increase Variable** with `1` to increment. To combine values visually, double-click the value chip in an assignment or collection action and use the arithmetic buttons. Actions sit directly below their event in execution order. Drag an action between rows to place it before or after a nested loop. An event’s **+ Add action** link appends to that event.

Ctrl-click to select multiple blocks, or Shift-click for a range. Use the Edit menu or right-click for Cut, Copy, Paste, Duplicate, and Delete. Undo restores the preceding sheet state and selection.

**Console.Print** can print a whole array, list, stack, queue, or dictionary. Collections are written as compact, JSON-style values, with quoted strings and dictionary keys. The formatter streams values and limits deeply nested aggregate previews. **Console.Write** emits text without a line break and **Console.Flush** flushes pending output. **Console.ReadLine** reads one line from standard input. In Studio, an input field appears when the program asks for a line. **Console.EndOfInput** reports whether the most recent read encountered EOF before reading a line.

### Debug a project

Open **JSON Inventory** and set a breakpoint on **Set report** inside the low-stock comparison. Click the gutter next to a block or select the block and press **F9**. Start **Debug** with **F6**. With no breakpoints set, Debug pauses at the first executable block.

- **F5** continues. **F10** steps over calls. **F11** steps into a FlowLang function or method. **Shift+F11** steps out to the caller. Use **Debug → Pause** to stop at the next block, or **Shift+F5** to end the session.
- The yellow marker shows the block about to execute. Select a **Call Stack** frame to jump to its source and inspect its **Locals and Globals**. The inventory report calls functions in **report.flow**, so stepping in also demonstrates cross-sheet navigation.
- Add watches such as `row + 1`, `entries.Count`, or `entry.quantity`. Watches read the selected frame's snapshot and support scalar operators, struct fields, collection counts, and JSON member and index previews. They do not run functions. Caller frames show the values captured at their call site. Breakpoints and watch expressions are saved per project on this machine.

The **Watch** dock can stay open next to Output, Problems, Debugger, or Profiler. **Application → Profile Run** reports each executed routine's call count and elapsed time, including self time with its callees subtracted. The Properties inspector saves descriptions and notes with each block, lets you disable executable blocks, and can invert comparisons and conditional loops. Register project data files with **Tools → Register Project Asset** to preview them under Assets.

### Reuse a module

Use **File → New Module** or **Import Module**. A `.module` sheet can contain reusable functions, types, methods, comments, and private globals. Select a function or type and check **Export from module** to make it available to direct importers. An imported symbol is qualified by its module name, such as `Inventory.LoadItems`. The Block Library lists the functions in scope, with typed arguments and **Go to Definition** for call actions. To give a module its own dependency, open its sheet and use **Add Dependency to Module**. Imports are relative paths and module names must be unique within the project.

**JSON Inventory** and **Inventory Audit** share `Inventory.module`. Try an invalid JSON file or a row missing its name to see the error paths. Declare `Optional<T>` with `Some(value)` or `None()`, and `Result<T, E>` with `Ok(value)` or `Err(error)`. Use `.HasValue` or `.IsOk` to choose the branch before reading `.Value` or `.Error`. **If Optional Has Value** and **If Result Succeeded** insert visual comparisons. Use **File.TryReadText** and **Json.TryParse** to handle errors in the sheet.

Interfaces, user-defined generics, and method overloading remain in the master specification. See [Publishing](docs/publishing.md) for cross-publishing kits and [Studio downloads](docs/studio-distribution.md) for the portable packages.

[Master development specification](FlowLang%20Master%20Development%20Specification.md) · [Architecture and dependencies](docs/foundation.md)
