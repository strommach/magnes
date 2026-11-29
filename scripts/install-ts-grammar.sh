#!/bin/sh
# Install a Tree-sitter parser (.dylib/.so) and highlights.scm for Magnes (mag).
#
# Usage:
#   ./scripts/install-ts-grammar.sh <lang> [git-repo-url] [subdir]
#
# Examples:
#   ./scripts/install-ts-grammar.sh c
#   ./scripts/install-ts-grammar.sh odin
#   ./scripts/install-ts-grammar.sh rust
#   ./scripts/install-ts-grammar.sh zig https://github.com/tree-sitter-grammars/tree-sitter-zig

set -eu

if [ $# -lt 1 ]; then
    echo "Usage: $0 <lang> [git-repo-url] [subdir]" >&2
    echo "Built-in languages: c cpp java python javascript typescript odin go rust c_sharp ruby lua" >&2
    exit 1
fi

LANG_NAME="$1"
REPO_URL="${2:-}"
SUBDIR="${3:-}"

if [ -z "$REPO_URL" ]; then
    case "$LANG_NAME" in
        c)          REPO_URL="https://github.com/tree-sitter/tree-sitter-c" ;;
        cpp)        REPO_URL="https://github.com/tree-sitter/tree-sitter-cpp" ;;
        java)       REPO_URL="https://github.com/tree-sitter/tree-sitter-java" ;;
        python)     REPO_URL="https://github.com/tree-sitter/tree-sitter-python" ;;
        javascript) REPO_URL="https://github.com/tree-sitter/tree-sitter-javascript" ;;
        typescript) REPO_URL="https://github.com/tree-sitter/tree-sitter-typescript"; SUBDIR="typescript" ;;
        odin)       REPO_URL="https://github.com/tree-sitter-grammars/tree-sitter-odin" ;;
        go)         REPO_URL="https://github.com/tree-sitter/tree-sitter-go" ;;
        rust)       REPO_URL="https://github.com/tree-sitter/tree-sitter-rust" ;;
        c_sharp)    REPO_URL="https://github.com/tree-sitter/tree-sitter-c-sharp" ;;
        ruby)       REPO_URL="https://github.com/tree-sitter/tree-sitter-ruby" ;;
        lua)        REPO_URL="https://github.com/tree-sitter-grammars/tree-sitter-lua" ;;
        *)
            echo "Unknown shorthand '$LANG_NAME'. Pass a git repo URL as argument 2." >&2
            exit 1
            ;;
    esac
fi

CONFIG_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/mag"
PARSER_DIR="$CONFIG_DIR/parsers"
QUERY_DIR="$CONFIG_DIR/queries/$LANG_NAME"
mkdir -p "$PARSER_DIR" "$QUERY_DIR"

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "Cloning $REPO_URL..."
git clone --depth 1 "$REPO_URL" "$TMP_DIR/repo"

SRC_ROOT="$TMP_DIR/repo"
if [ -n "$SUBDIR" ]; then
    SRC_ROOT="$SRC_ROOT/$SUBDIR"
fi

if [ ! -f "$SRC_ROOT/src/parser.c" ] && command -v tree-sitter >/dev/null 2>&1; then
    echo "Generating parser with tree-sitter-cli..."
    (cd "$SRC_ROOT" && tree-sitter generate)
fi

UNAME_S="$(uname -s)"
if [ "$UNAME_S" = "Darwin" ]; then
    EXT="dylib"
    SHFLAGS="-dynamiclib -fPIC"
else
    EXT="so"
    SHFLAGS="-shared -fPIC"
fi

OUT_LIB="$PARSER_DIR/$LANG_NAME.$EXT"
SRCS="$SRC_ROOT/src/parser.c"
CC_BIN="${CC:-cc}"

if [ -f "$SRC_ROOT/src/scanner.c" ]; then
    SRCS="$SRCS $SRC_ROOT/src/scanner.c"
elif [ -f "$SRC_ROOT/src/scanner.cc" ]; then
    SRCS="$SRCS $SRC_ROOT/src/scanner.cc"
    CC_BIN="${CXX:-c++}"
fi

echo "Compiling $OUT_LIB..."
# shellcheck disable=SC2086
$CC_BIN -O2 $SHFLAGS -I"$SRC_ROOT/src" $SRCS -o "$OUT_LIB"

if [ -f "$SRC_ROOT/queries/highlights.scm" ]; then
    cp "$SRC_ROOT/queries/highlights.scm" "$QUERY_DIR/highlights.scm"
elif [ -f "$TMP_DIR/repo/queries/highlights.scm" ]; then
    cp "$TMP_DIR/repo/queries/highlights.scm" "$QUERY_DIR/highlights.scm"
else
    echo "Warning: highlights.scm not found in repo; add one to $QUERY_DIR/highlights.scm" >&2
fi

echo "Installed Tree-sitter grammar for '$LANG_NAME':"
echo "  Parser: $OUT_LIB"
echo "  Query:  $QUERY_DIR/highlights.scm"
