# Magnes (`mag`)

**Magnes (`mag`)** is a clean-room, minimalist modal terminal editor written in strict C99 and powered by [`editcore`](vendor/editcore) (`libeditcore`), [`iridium`](vendor/iridium), [`rigel`](vendor/rigel), and embedded LuaJIT.

## Highlights

- **Huge-File Ready:** Opens files via `mmap` + `ec_doc_create_borrowed` with atomic `mkstemp`/`fsync`/`rename` saves.
- **Ergonomic Modal UX:** Normal / Insert / Select / Command modes with built-in Kakoune-style floating `which-key` popups generated directly from the live keymap trie.
- **Deadlock-Free Shell Pipes:** Kakoune-style `|cmd<CR>` (multi-cursor atomic filter), `!cmd<CR>` (insert stdout), and `<M-|>cmd<CR>` (run into statusline or `*shell*` scratch buffer) backed by non-blocking `poll()`.
- **Builtin Fast Navigation:** Zero-dependency floating modal pickers powered by vendored [`iridium`](vendor/iridium) and [`rigel`](vendor/rigel) with live preview and match highlighting for files (`<Space>f`), live regex grep (`<Space>/`), and MRU buffer switching/closing (`<Space>b`).
- **Lightweight Syntax Highlighting:** Out-of-the-box highlighting for C, C++, Java, Python, JS/TS, Odin, Go, Rust, C#, Ruby, and Lua with automatic on-demand `dlopen` Tree-sitter upgrade—see [docs/SYNTAX.md](docs/SYNTAX.md).
- **Lightweight LuaJIT Config & Plugins:** Configure keymaps, commands, lifecycle events, extmarks, popups, and async subprocesses (LSP-ready) in `~/.config/mag/`.

## Building & Testing

Requires a C99 compiler (`clang` or `gcc`), `make` (or `cmake`), and `luajit` (discoverable via `pkg-config`). No external CLI tools are required for file finding or live grep.

### Make

```sh
make                          # Build debug binary (build/mag)
make release                  # Build optimized release binary (build/release/mag)
make install PREFIX=~/.local  # Build release & install mag + runtime script
make uninstall PREFIX=~/.local
make test                     # Build and run all unit and integration tests
make san                      # Run all tests under AddressSanitizer + UndefinedBehaviorSanitizer
make clean                    # Remove build artifacts
```

### CMake

```sh
cmake -B build-cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-cmake
ctest --test-dir build-cmake --output-on-failure
cmake --install build-cmake --prefix ~/.local
```

### Usage

```sh
./build/mag [file...]
./build/mag --version
./build/mag --selftest
./build/mag --no-config [file...]
```

## Keybindings

| Keys | Action |
| :--- | :--- |
| `h`/`j`/`k`/`l`, `w`/`b`/`e`, `W`/`B`/`E`, `f`/`F`/`t`/`T` | Core word, WORD, and inline char motions |
| `{`/`}`, `%`, `*`/`#`, `H`/`M`/`L` | Paragraphs, matching brackets, word search, viewport top/mid/bottom |
| `gh` / `gs` / `gl` / `gg` / `ge` | Goto line start, first non-blank, line end, file top, file end (`g` shows `which-key`) |
| `iw`/`aw`, `iW`/`aW`, `ip`/`ap`, `i(`/`i[`/`i{`/`i<`/`i"`/`i'`/`` i` `` | Intuitive text objects with `d`/`c`/`y`/`v` (`di`/`da`/`vi`/`va` show `which-key`) |
| `u` / `U` (or `<C-r>`) | Undo / Redo |
| `x` / `Y` / `D` / `C` | Delete char (multi-cursor & count aware) / Yank / Delete / Change to EOL |
| `v` / `V` / `X` | Char select / Line select / Kakoune line-extending select |
| `<C-n>`, `<M-k>`/`<M-j>` (`<C-Up>`/`<C-Down>`) | Add next word match / add cursor above or below |
| `m` (`mk`, `mj`, `m*`, `m/`, `mn`/`mp`, `m,`, `md`, `mf`, `ml`) | Multi-cursor hub (`which-key`): spawn, cycle main, keep primary, drop primary/first/last |
| `\|cmd<CR>` / `!cmd<CR>` / `<M-\|>cmd<CR>` | Filter selection(s) / Insert stdout / Run to status or `*shell*` |
| `:!<cmd>`, `:make [args]`, `:<PATH-cmd>` | Run arbitrary shell commands (e.g. `:make`, `:cc main.c -o main && ./main`) and view output |
| `<Space>f` / `<Space>/` / `<Space>b` | Builtin file finder (`iridium`+`rigel`) / Live grep (`rigel`) / MRU buffer switcher (`<C-d>` closes) |
| `<Space><Space>`, `[b`, `]b` | Alternate / previous / next buffer |
| `<Space>w` / `<Space>q` | Save / Quit |
| `<Space>p` | Pipe helpers from `runtime/default_init.lua` (`s` sort, `u` unique, `j` `jq`, `t` trim) |

## Lua Configuration & Plugins (`~/.config/mag/`)

Magnes automatically loads:
1. `runtime/default_init.lua`
2. `~/.config/mag/plugins/*.lua` (and adds `~/.config/mag/plugins/` to `package.path`)
3. `~/.config/mag/init.lua`

```lua
-- Keymaps & which-key groups
mag.group("n", "<Space>c", "custom")
mag.map("n", "<Space>cf", function() mag.pipe("clang-format") end, "format selection")

-- Custom commands
mag.cmd("WordCount", function() mag.pipe_run("wc -w") end, "Count words")

-- Lifecycle events + extmark highlights (syntax/diagnostics)
mag.on("BufChange", function(ev)
    -- ev.buf, ev.delta (TSInputEdit-compatible byte & line/col delta)
    ev.buf:clear_marks("diag")
end)

-- Async background processes (e.g. LSP servers, linters) + floating popups
local lsp = mag.spawn({ "clangd", "--log=error" }, {
    on_stdout = function(chunk) mag.popup("LSP", chunk) end,
    on_exit = function(code) mag.notify("lsp exited: " .. code) end,
})
```
