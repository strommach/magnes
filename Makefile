CC      ?= cc
AR      ?= ar
UNAME_S := $(shell uname -s)

PREFIX  ?= /usr/local
BINDIR  := $(PREFIX)/bin
DATADIR := $(PREFIX)/share/magnes

WARN_FLAGS  := -Wall -Wextra -Werror -Wshadow -Wconversion \
               -Wstrict-prototypes -Wmissing-prototypes
CFLAGS_BASE := -std=c99 -pedantic -D_POSIX_C_SOURCE=200809L $(WARN_FLAGS)
CFLAGS_OPT  := -O2 -DNDEBUG
CFLAGS_DBG  := -O1 -g
CFLAGS_SAN  := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer

BUILD_DIR   := build
OBJ_DIR     := $(BUILD_DIR)/obj
REL_DIR     := $(BUILD_DIR)/release
REL_OBJ_DIR := $(REL_DIR)/obj
EC_OBJ_DIR  := $(BUILD_DIR)/editcore/obj
SAN_DIR     := $(BUILD_DIR)/san
SAN_EC_DIR  := $(SAN_DIR)/editcore/obj

EC_DIR      := vendor/editcore
EC_INC      := -I$(EC_DIR)/include -I$(EC_DIR)/src
EC_SRCS     := $(wildcard $(EC_DIR)/src/*.c)
EC_OBJS     := $(patsubst $(EC_DIR)/src/%.c,$(EC_OBJ_DIR)/%.o,$(EC_SRCS))
EC_SAN_OBJS := $(patsubst $(EC_DIR)/src/%.c,$(SAN_EC_DIR)/%.o,$(EC_SRCS))
EC_LIB      := $(BUILD_DIR)/editcore/libeditcore.a
EC_SAN_LIB  := $(SAN_DIR)/editcore/libeditcore.a

LUA_PC := $(shell pkg-config --exists luajit && echo luajit || (pkg-config --exists lua && echo lua || echo ""))
ifneq ($(LUA_PC),)
  LUA_RAW_CFLAGS := $(shell pkg-config --cflags $(LUA_PC))
  LUA_CFLAGS     := $(patsubst -I%,-isystem %,$(LUA_RAW_CFLAGS))
  LUA_LIBS       := $(shell pkg-config --libs $(LUA_PC))
  ifeq ($(LUA_PC),luajit)
    LUA_CFLAGS   += -DMAG_HAS_LUAJIT=1
  endif
else
  LUA_PREFIX := $(shell command -v brew >/dev/null 2>&1 && brew --prefix luajit 2>/dev/null || echo /usr/local)
  LUA_CFLAGS := -isystem $(LUA_PREFIX)/include/luajit-2.1 -DMAG_HAS_LUAJIT=1
  LUA_LIBS   := -L$(LUA_PREFIX)/lib -lluajit-5.1
endif

ifeq ($(UNAME_S),Linux)
  PLATFORM_LIBS := -lm -ldl
else
  PLATFORM_LIBS :=
endif

MAG_DEFS     := -DMAG_RUNTIME_DIR=\"$(DATADIR)/runtime\"
MAG_INC      := -Isrc -I$(EC_DIR)/include $(LUA_CFLAGS) $(MAG_DEFS)
MAG_ALL_SRCS := $(wildcard src/*.c)
MAG_LIB_SRCS := $(filter-out src/main.c,$(MAG_ALL_SRCS))
MAG_LIB_OBJS := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(MAG_LIB_SRCS))
MAG_REL_OBJS := $(patsubst src/%.c,$(REL_OBJ_DIR)/%.o,$(MAG_LIB_SRCS))
MAG_SAN_OBJS := $(patsubst src/%.c,$(SAN_DIR)/%.o,$(MAG_LIB_SRCS))
MAG_MAIN_OBJ := $(OBJ_DIR)/main.o
MAG_REL_MAIN := $(REL_OBJ_DIR)/main.o
MAG_LIB      := $(BUILD_DIR)/libmagnes.a
MAG_REL_LIB  := $(REL_DIR)/libmagnes.a
MAG_SAN_LIB  := $(SAN_DIR)/libmagnes.a
MAG_BIN      := $(BUILD_DIR)/mag
MAG_REL_BIN  := $(REL_DIR)/mag

TEST_SRCS    := $(wildcard tests/test_*.c)
TEST_BINS    := $(patsubst tests/%.c,$(BUILD_DIR)/%,$(TEST_SRCS))
SAN_BINS     := $(patsubst tests/%.c,$(SAN_DIR)/%,$(TEST_SRCS))

.PHONY: all bin release install uninstall test san editcore-test clean

all: bin

bin: $(MAG_BIN)

release: $(MAG_REL_BIN)

$(OBJ_DIR) $(REL_OBJ_DIR) $(EC_OBJ_DIR) $(SAN_DIR) $(SAN_EC_DIR):
	@mkdir -p $@

# libeditcore (built out-of-tree inside build/ so vendor/editcore stays clean)
$(EC_OBJ_DIR)/%.o: $(EC_DIR)/src/%.c $(EC_DIR)/include/editcore.h $(EC_DIR)/src/ec_internal.h | $(EC_OBJ_DIR)
	$(CC) $(CFLAGS_BASE) $(CFLAGS_OPT) $(EC_INC) -c $< -o $@

$(SAN_EC_DIR)/%.o: $(EC_DIR)/src/%.c $(EC_DIR)/include/editcore.h $(EC_DIR)/src/ec_internal.h | $(SAN_EC_DIR)
	$(CC) $(CFLAGS_BASE) $(CFLAGS_SAN) $(EC_INC) -c $< -o $@

$(EC_LIB): $(EC_OBJS)
	$(AR) rcs $@ $(EC_OBJS)

$(EC_SAN_LIB): $(EC_SAN_OBJS)
	$(AR) rcs $@ $(EC_SAN_OBJS)

# magnes core static library (debug, release, sanitizer)
$(OBJ_DIR)/%.o: src/%.c $(wildcard src/*.h) $(EC_DIR)/include/editcore.h | $(OBJ_DIR)
	$(CC) $(CFLAGS_BASE) $(CFLAGS_DBG) $(MAG_INC) -c $< -o $@

$(REL_OBJ_DIR)/%.o: src/%.c $(wildcard src/*.h) $(EC_DIR)/include/editcore.h | $(REL_OBJ_DIR)
	$(CC) $(CFLAGS_BASE) $(CFLAGS_OPT) $(MAG_INC) -c $< -o $@

$(SAN_DIR)/%.o: src/%.c $(wildcard src/*.h) $(EC_DIR)/include/editcore.h | $(SAN_DIR)
	$(CC) $(CFLAGS_BASE) $(CFLAGS_SAN) $(MAG_INC) -c $< -o $@

$(MAG_LIB): $(MAG_LIB_OBJS)
	$(AR) rcs $@ $(MAG_LIB_OBJS)

$(MAG_REL_LIB): $(MAG_REL_OBJS)
	$(AR) rcs $@ $(MAG_REL_OBJS)

$(MAG_SAN_LIB): $(MAG_SAN_OBJS)
	$(AR) rcs $@ $(MAG_SAN_OBJS)

# mag executables
$(MAG_BIN): $(MAG_MAIN_OBJ) $(MAG_LIB) $(EC_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS_DBG) $(MAG_MAIN_OBJ) $(MAG_LIB) $(EC_LIB) $(LUA_LIBS) $(PLATFORM_LIBS) -o $@

$(MAG_REL_BIN): $(MAG_REL_MAIN) $(MAG_REL_LIB) $(EC_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS_OPT) $(MAG_REL_MAIN) $(MAG_REL_LIB) $(EC_LIB) $(LUA_LIBS) $(PLATFORM_LIBS) -o $@

install: release
	@mkdir -p "$(DESTDIR)$(BINDIR)" "$(DESTDIR)$(DATADIR)/runtime"
	install -m 0755 $(MAG_REL_BIN) "$(DESTDIR)$(BINDIR)/mag"
	install -m 0644 runtime/default_init.lua "$(DESTDIR)$(DATADIR)/runtime/default_init.lua"
	@echo "Installed mag to $(DESTDIR)$(BINDIR)/mag"

uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/mag"
	rm -rf "$(DESTDIR)$(DATADIR)"
	@echo "Uninstalled mag from $(DESTDIR)$(PREFIX)"

# tests
$(BUILD_DIR)/test_%: tests/test_%.c $(wildcard tests/*.h) $(MAG_LIB) $(EC_LIB) | $(OBJ_DIR)
	$(CC) $(CFLAGS_BASE) $(CFLAGS_DBG) $(MAG_INC) -Itests $< $(MAG_LIB) $(EC_LIB) $(LUA_LIBS) $(PLATFORM_LIBS) -o $@

$(SAN_DIR)/test_%: tests/test_%.c $(wildcard tests/*.h) $(MAG_SAN_LIB) $(EC_SAN_LIB) | $(SAN_DIR)
	$(CC) $(CFLAGS_BASE) $(CFLAGS_SAN) $(MAG_INC) -Itests $< $(MAG_SAN_LIB) $(EC_SAN_LIB) $(LUA_LIBS) $(PLATFORM_LIBS) -o $@

test: $(TEST_BINS)
	@if [ -z "$(TEST_BINS)" ]; then \
		echo "No tests found."; \
	else \
		for bin in $(TEST_BINS); do \
			echo "Running $$bin..."; \
			./$$bin || exit 1; \
		done; \
	fi

san: $(SAN_BINS)
	@if [ -z "$(SAN_BINS)" ]; then \
		echo "No tests found."; \
	else \
		for bin in $(SAN_BINS); do \
			echo "Running (san) $$bin..."; \
			./$$bin || exit 1; \
		done; \
	fi

editcore-test:
	$(MAKE) -C $(EC_DIR) test

clean:
	rm -rf $(BUILD_DIR)
