# Syntax Highlighting in Magnes (`mag`)

Magnes uses a zero-bloat, two-tier syntax highlighting engine (`src/syntax.c`) built directly on `libeditcore` extmarks (`MAG_MARK_NS_SYNTAX`):

1. **Tier 1 — On-demand `dlopen` Tree-sitter:** If `libtree-sitter` and a grammar shared library (`<lang>.dylib` / `<lang>.so`) plus `highlights.scm` are present, Magnes dynamically loads them at runtime and performs incremental AST parsing using `ec_edit_delta` → `TSInputEdit`.
2. **Tier 2 — Built-in Fast Highlighter:** When a Tree-sitter grammar is not installed for a language, Magnes automatically falls back to a built-in zero-dependency highlighter so code is highlighted immediately out of the box.

Run `:Syntax` inside `mag` at any time to see the detected language and active backend (`tree-sitter`, `builtin`, or `none`).

## Supported Out-of-the-Box Languages

| Language | Language ID | Default Extensions |
| :--- | :--- | :--- |
| C | `c` | `.c`, `.h` |
| C++ | `cpp` | `.cc`, `.cpp`, `.cxx`, `.hh`, `.hpp`, `.hxx` |
| Java | `java` | `.java` |
| Python | `python` | `.py`, `.pyi` |
| JavaScript | `javascript` | `.js`, `.mjs`, `.cjs`, `.jsx` |
| TypeScript | `typescript` | `.ts`, `.mts`, `.cts`, `.tsx` |
| Odin | `odin` | `.odin` |
| Go | `go` | `.go` |
| Rust | `rust` | `.rs` |
| C# | `c_sharp` | `.cs` |
| Ruby | `ruby` | `.rb`, `.rake` |
| Lua | `lua` | `.lua` |

## Enabling Tree-sitter Grammars

1. Install the `libtree-sitter` shared library (no need to recompile `mag`!):
   - **macOS (Homebrew):** `brew install tree-sitter` (ensure `libtree-sitter.dylib` is in `/opt/homebrew/lib` or `/usr/local/lib`)
   - **Linux:** install your distro's `libtree-sitter` package (`libtree-sitter.so`)
2. Install any grammar with the bundled helper script:
   ```sh
   ./scripts/install-ts-grammar.sh c
   ./scripts/install-ts-grammar.sh odin
   ./scripts/install-ts-grammar.sh rust
   ./scripts/install-ts-grammar.sh python
   ```
   This compiles the parser into `~/.config/mag/parsers/<lang>.dylib` (or `.so`) and installs its highlight query to `~/.config/mag/queries/<lang>/highlights.scm`.

   > **Tip:** Magnes also automatically checks `~/.local/share/nvim/site/parser/<lang>.so` if you already have Neovim Tree-sitter parsers installed.

## Adding Your Own Language

Adding any custom language (e.g. Zig, Elixir, GLSL, Nix) takes two steps:

1. **Install its Tree-sitter grammar:**
   ```sh
   ./scripts/install-ts-grammar.sh zig https://github.com/tree-sitter-grammars/tree-sitter-zig
   ```
2. **Map its file extension in `~/.config/mag/init.lua`:**
   ```lua
   mag.syntax_register(".zig", "zig")
   ```

To map an extra extension onto an existing built-in highlighter (for example `.glsl` as `c` or `.h.in` as `c`), just register it in `init.lua`:

```lua
mag.syntax_register(".glsl", "c")
```
