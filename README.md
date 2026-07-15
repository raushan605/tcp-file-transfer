# ftransfer — TCP File Transfer Utility (C Implementation)

A reliable, cross-platform TCP file transfer utility written in **C11**.  
Supports files up to **16 GiB**, per-chunk CRC-32, end-to-end SHA-256 verification,
adaptive zlib compression, and a sliding-window protocol for maximum throughput.

---

## Requirements

- GCC (or Clang) with C11 support
- **zlib** development library (`libz-dev` / `zlib-devel`)
- POSIX threads (included on Linux/macOS)

```bash
# Ubuntu / Debian
sudo apt install gcc libz-dev

# Fedora / RHEL
sudo dnf install gcc zlib-devel
```

---

## Build

```bash
# Build the main binary  (ftransfer_c)
make

# Build and run all tests
make tests

# Remove build artefacts
make clean
```

---

## Quick Start

### 1. Start the receiver (server)

```bash
./ftransfer_c receive --port 5001 --output-dir ./downloads
```

### 2. Send a file

```bash
./ftransfer_c send --host 192.168.1.10 --port 5001 --file /path/to/bigfile.iso
```

Output on success:

```
Transfer complete
  Sent:          4.00 GiB
  Chunks:        4096
  Retransmits:   0
  Duration:      38.24 s
  Avg speed:     107.04 MiB/s
```

---

## All Options

### `send`

| Flag | Default | Description |
|------|---------|-------------|
| `--host HOST` | *(required)* | Receiver hostname or IP |
| `--port PORT` | `5001` | TCP port |
| `--file PATH` | *(required)* | Local file to transfer |
| `--name NAME` | basename of `--file` | Override filename on server |
| `--chunk-size SIZE` | `1M` | Chunk size (`256K`, `4M`, etc.) |
| `--window-size N` | `8` | Sliding-window width |
| `--no-compress` | off | Disable per-chunk compression |
| `--timeout SECS` | `60` | Socket idle timeout |
| `--log-level LEVEL` | `info` | `debug`/`info`/`warn`/`error` |

### `receive`

| Flag | Default | Description |
|------|---------|-------------|
| `--host HOST` | `0.0.0.0` | Interface to bind |
| `--port PORT` | `5001` | TCP port |
| `--output-dir DIR` | *(required)* | Directory to save files |
| `--max-file-size SIZE` | none | Reject files larger than this |
| `--overwrite` | off | Overwrite existing files |
| `--timeout SECS` | `60` | Per-connection timeout |
| `--log-level LEVEL` | `info` | `debug`/`info`/`warn`/`error` |

Size suffixes: `K` (KiB), `M` (MiB), `G` (GiB).

---

## Run Tests

```bash
make tests
```

| Test binary | What it tests |
|-------------|---------------|
| `tests/test_integrity` | SHA-256 (FIPS 180-4) and CRC-32 (IEEE 802.3) |
| `tests/test_compression` | zlib compress/decompress, adaptive skip |
| `tests/test_protocol` | Header framing, send/recv over socket pairs, JSON helpers |
| `tests/test_server_client` | End-to-end transfers over real localhost TCP |

---

## Project Structure

```
src/
  protocol.h/c      — Binary framing (16-byte header, JSON control msgs, chunk msgs)
  integrity.h/c     — SHA-256 (pure C, no OpenSSL) + CRC-32
  compression.h/c   — Adaptive zlib wrapper
  utils.h/c         — Progress bar, size/speed formatters, logging
  server.h/c        — FileReceiver: threaded TCP listener, OOO chunk buffering
  client.h/c        — FileSender: sliding-window ARQ with pthreads
  main.c            — CLI entry point (send / receive subcommands)

tests/
  testing.h             — Minimal single-header test framework
  test_integrity.c
  test_compression.c
  test_protocol.c
  test_server_client.c

docs/project_description.md — Architecture, C4 diagrams, performance analysis
```

---

## Architecture Overview

```
┌──────────────────────────────┐    TCP     ┌──────────────────────────────┐
│    FileSender (client.c)     │◄──────────►│  FileReceiver (server.c)     │
│                              │            │                              │
│  1. HELLO (negotiate)        │───────────►│ Negotiate chunk/window/zip   │
│  2. FILE_INFO                │───────────►│ Check size, sanitise name    │
│  3. CHUNK × N  ══════════════│═══════════►│ CRC verify → decompress      │
│     (sliding window N=8)     │◄═══════════│ OOO buffer → sequential write│
│     ACK/NACK ◄──────────────│            │ → send ACK / NACK            │
│  4. TRANSFER_COMPLETE        │───────────►│ SHA-256 verify               │
│                              │◄───────────│ rename .part → final name    │
│                              │◄───────────│ VERIFY_OK / VERIFY_FAIL      │
└──────────────────────────────┘            └──────────────────────────────┘
```

See [docs/project_description.md](docs/project_description.md) for full details,
C4 diagrams, and performance analysis.
