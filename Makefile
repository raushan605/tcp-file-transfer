# ftransfer — Makefile
# Targets: all (binary), tests, clean
#
# Dependencies: zlib (libz), POSIX threads (libpthread), libm
#
# Build:    make
# Tests:    make tests
# Clean:    make clean

CC      := gcc
CFLAGS  := -Wall -Wextra -O2 -std=c11 -D_POSIX_C_SOURCE=200809L \
            -Isrc
LDFLAGS := -lz -lpthread -lm

SRCDIR  := src
TESTDIR := tests
BINDIR  := .

# ── Source objects ────────────────────────────────────────────────────────────
CORE_SRCS := $(SRCDIR)/protocol.c \
             $(SRCDIR)/integrity.c \
             $(SRCDIR)/compression.c \
             $(SRCDIR)/utils.c \
             $(SRCDIR)/server.c \
             $(SRCDIR)/client.c

CORE_OBJS := $(CORE_SRCS:.c=.o)
MAIN_OBJ  := $(SRCDIR)/main.o

TARGET    := ftransfer_c

# ── Default target ────────────────────────────────────────────────────────────
.PHONY: all
all: $(TARGET)

$(TARGET): $(CORE_OBJS) $(MAIN_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)
	@echo "Built: $@"

$(SRCDIR)/%.o: $(SRCDIR)/%.c
	$(CC) $(CFLAGS) -c -o $@ $<

# ── Tests ─────────────────────────────────────────────────────────────────────
TEST_BINS := $(TESTDIR)/test_integrity \
             $(TESTDIR)/test_compression \
             $(TESTDIR)/test_protocol \
             $(TESTDIR)/test_server_client

.PHONY: tests
tests: $(TEST_BINS)
	@echo ""
	@echo "Running tests..."
	@echo "================"
	@fail=0; \
	for t in $(TEST_BINS); do \
		echo ""; \
		$$t || fail=1; \
	done; \
	echo ""; \
	echo "================"; \
	if [ $$fail -eq 0 ]; then echo "ALL TESTS PASSED"; else echo "SOME TESTS FAILED"; fi; \
	exit $$fail

$(TESTDIR)/test_integrity: $(TESTDIR)/test_integrity.c \
                            $(SRCDIR)/integrity.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(TESTDIR)/test_compression: $(TESTDIR)/test_compression.c \
                              $(SRCDIR)/compression.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(TESTDIR)/test_protocol: $(TESTDIR)/test_protocol.c \
                           $(SRCDIR)/protocol.o \
                           $(SRCDIR)/utils.o
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(TESTDIR)/test_server_client: $(TESTDIR)/test_server_client.c \
                                $(CORE_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

# ── Clean ─────────────────────────────────────────────────────────────────────
.PHONY: clean
clean:
	rm -f $(SRCDIR)/*.o $(TARGET) $(TEST_BINS)
	find . -name "*.part" -delete 2>/dev/null; true

# ── Dependency tracking (optional, requires gcc -MM) ─────────────────────────
.PHONY: deps
deps:
	$(CC) $(CFLAGS) -MM $(CORE_SRCS) $(SRCDIR)/main.c > .depend

-include .depend
