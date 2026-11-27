cc      := "clang"
ts_inc  := `pkg-config --cflags tree-sitter`
ts_libs := `pkg-config --libs tree-sitter`

cflags  := "-std=c99 -Wall -Wextra -g -Isrc " + ts_inc
ldflags := ts_libs + " -L$TS_HASKELL_LIB -ltree-sitter-haskell -Wl,-rpath,$TS_HASKELL_LIB -lpthread"

srcs := "src/base/base_arena.c \
         src/base/base_string.c \
         src/os/os_linux.c \
         src/os/os_thread_linux.c \
         src/json/json.c \
         src/lsp/rpc.c \
         src/lsp/document.c \
         src/lsp/symbols.c \
         src/lsp/ghci_session.c \
         src/lsp/index.c \
         src/lsp/lsp.c \
         src/ts/ts.c \
         src/main.c"

build:
    mkdir -p dist
    {{cc}} {{cflags}} {{srcs}} {{ldflags}} -o dist/hsls-lite

clean:
    rm -f hsls-lite
