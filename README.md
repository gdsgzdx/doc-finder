# doc_finder

[![CI](https://github.com/gdsgzdx/doc-finder/actions/workflows/ci.yml/badge.svg)](https://github.com/gdsgzdx/doc-finder/actions/workflows/ci.yml)
[![Version](https://img.shields.io/badge/version-2.0.0-brightgreen.svg)](https://github.com/gdsgzdx/doc-finder/releases/tag/v2.0.0)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-blue.svg)](https://en.cppreference.com/w/cpp/17)
[![CMake](https://img.shields.io/badge/CMake-3.16%2B-064F8C.svg)](https://cmake.org/)
[![License: MIT](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)

**English** | [简体中文](README.zh-CN.md)

`doc_finder` is a fast, **zero-dependency C++17** local full-text search engine and CLI. Version **2.0.0** introduces the **DFI3** Delta+Varint compressed binary index with cross-platform **`mmap` on-demand posting decoding**, **multithreaded deterministic sharded indexing**, and **WAND Top-K pruning** — achieving **71.9% index compression (3.56x)**, **3.85x parallel indexing speedup**, **~9 ms cold-start loads**, and **10.3x faster Top-K disjunctive search** with **100% exact Okapi BM25 ranking**.

![doc_finder search demo](assets/search-demo.png)

---

## Features

- **Zero External Dependencies**: Pure C++17 standard library (`std::filesystem`, `std::thread`, standard containers) + native OS `mmap` (`CreateFileMappingW`/`MapViewOfFile` on Windows, `mmap(2)` on POSIX) + CMake/CTest.
- **DFI3 Compressed Binary Format + `mmap` On-Demand Decoding**:
  - Sorted `doc_id` and token `positions` lists are compressed via **Delta encoding + LEB128 Varint**, reducing index disk footprint by **~72% (3.56x)** vs uncompressed fixed-width postings.
  - Queries map the index file via a cross-platform RAII `MappedFile`, parsing only document metadata and the term dictionary `(term -> file_offset, byte_len, df, max_bm25)` at startup (**0 posting lists eagerly deserialized**), and decoding only the hit terms' posting lists on demand.
  - Explicit little-endian encoding, fast slicing-by-8 IEEE 802.3 CRC32 verification, strict OOM pre-allocation bounds checks, and Windows-safe `mmap` handle release before `.tmp`/`.bak` atomic replacement.
- **Multithreaded Deterministic Indexing (`--threads <N>`)**:
  - Shards files across `std::thread` workers (defaulting to `std::thread::hardware_concurrency()`) to read, tokenize, and construct lock-free local posting blocks in parallel, followed by a deterministic `doc_id`-ordered main-thread merge.
  - Produces **byte-for-byte identical `DFI3` files** and identical rankings regardless of thread count (`--threads 1` vs `--threads 4`).
- **WAND Top-K Pruning (100% Exact BM25 Equivalence)**:
  - Uses precomputed per-term `max_bm25` upper bounds stored in the `DFI3` dictionary to execute classic **WAND (Weak AND)** Top-K pruning with galloping cursor skips on multi-term `OR` / free-term queries.
  - Skips **~89.7%** of candidate evaluations on 10,000-doc multi-term queries while guaranteeing **100% identical Top-K order and BM25 scores** vs brute-force scoring.
  - Complex `AND` / `NOT` / exact `"phrase"` queries run through the exact positional AST evaluation path.
- **Okapi BM25, Rich Queries & CJK Support**:
  - Smoothed non-negative IDF (`k1 = 1.2`, `b = 0.75`), implicit/explicit `AND`, `OR`, `NOT`/`-term`, `(...)`, exact `"phrase"` matching, and built-in UTF-8 + overlapping CJK bigram tokenization.
  - Highlighted UTF-8-safe context snippets, `--json` output, incremental indexing (`mtime` + size), and built-in 10,000-doc `bench`.

---

## Architecture (v2.0.0)

```mermaid
flowchart LR
    Dir["Document Directory"] --> Scanner["DocumentScanner\n(Incremental + Ignore Rules)"]
    Scanner --> Workers["std::thread Shards\n(Parallel Read + UTF-8/CJK Tokenize\n+ Local Posting Blocks)"]
    Workers --> Merge["Deterministic doc_id Merge\n(InvertedIndex)"]
    Merge --> Save["DFI3 Encoder\n(Delta + LEB128 Varint\n+ max_bm25 + CRC32)"]
    Save --> Disk[("index.bin (DFI3)")]
    Disk --> MMap["RAII MappedFile\n(Win32 MapViewOfFile / POSIX mmap)\nDict + Doc Metadata Only"]
    Query["CLI Query"] --> Parser["Boolean & Phrase\nQueryParser (AST)"]
    Parser --> Dispatch{"Pure OR / Free-Term\nTop-K?"}
    Dispatch -- Yes --> WAND["WAND Top-K Pruner\n(max_bm25 + Galloping Skip\n+ On-Demand Light Decode)"]
    Dispatch -- No --> AST["Exact AST Evaluator\n(AND / NOT / Positional Phrase\n+ On-Demand Decode)"]
    MMap --> WAND
    MMap --> AST
    WAND --> Snippet["SnippetExtractor\n(UTF-8 Safe Highlight)"]
    AST --> Snippet
    Snippet --> Output["CLI Output (Text / JSON)"]
```

### How Multithreaded Indexing & WAND Work

1. **Deterministic Parallel Indexing**: `DocumentScanner` sorts discovered paths lexicographically and partitions pending files into contiguous slices across `T` worker threads. Each thread builds an isolated `IndexShard` with zero mutex contention. The main thread remaps contiguous `doc_id` ranges and merges shards in strict shard order, appending already-sorted postings in amortized `O(1)` time.
2. **WAND Top-K Pruning**: Every dictionary entry in `DFI3` stores `max_bm25` — the exact maximum BM25 score achievable by any document in that term's posting list. During multi-term `OR` Top-K retrieval, active term cursors are kept ordered by current `doc_id`. WAND sums upper bounds up to a pivot term reaching the current Top-K threshold; any document before the pivot is mathematically unable to enter the Top-K and is bypassed via galloping search without BM25 evaluation.

---

## Quick Start

### Prerequisites

- CMake 3.16+
- Any C++17 compiler (MSVC, GCC, Clang, or MinGW-w64)

### Build & Test

**Windows (MSVC):**

```powershell
cmake -S . -B build -DDOC_FINDER_BUILD_TESTS=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

**Linux / macOS (GCC / Clang):**

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DDOC_FINDER_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

**Windows (MinGW-w64 / MSYS2):**

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release -DDOC_FINDER_BUILD_TESTS=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

---

## Usage & Real Output

Default index file: `.doc_finder/index.bin` (override with `--store <path>`).

### 1. Parallel Indexing & Incremental Update

```bash
# Initial multi-threaded index (--threads defaults to hardware_concurrency())
./build/doc_finder index examples/documents --threads 4
# Indexed 6 document(s) (added: 6, updated: 0, unchanged: 0, removed: 0), 425 term(s) using 4 thread(s) in 5.5 ms.

# Re-run to incrementally skip unchanged files without decoding postings or rewriting disk
./build/doc_finder index examples/documents
# Indexed 6 document(s) (added: 0, updated: 0, unchanged: 6, removed: 0), 425 term(s) using 6 thread(s) in 1.5 ms.
```

### 2. Boolean, Phrase, WAND OR & Chinese Queries

```bash
# Boolean expression with exclusion and BM25 ranking
./build/doc_finder search "(bm25 OR crc32) -legacy" --limit 2

# Exact phrase search (in PowerShell 5.1, escape inner quotes as '\"inverted index\"')
./build/doc_finder search '"inverted index"' --limit 2

# Chinese full-text search
./build/doc_finder search "倒排索引" --limit 2
```

### 3. JSON Output, Stats & Clear

```bash
./build/doc_finder search "crc32" --json
./build/doc_finder search "bm25" --no-snippet
./build/doc_finder stats
./build/doc_finder stats --json
./build/doc_finder clear
```

---

## Benchmark (10,000 Documents)

Run the built-in reproducible benchmark:

```bash
./build/doc_finder bench --docs 10000 --queries 200 --threads 8
```

Measured on Windows 11 (x64, MSVC 19.51 Release):

| Metric | Measured Result |
| :--- | :--- |
| Synthetic Corpus | **10,000 docs**, 1,378,029 tokens (9.19 MB), 10,124 unique terms |
| Single-Thread Indexing (`1T`) | 165.87 ms (55.40 MB/s) |
| Parallel Indexing (`8T`) | **43.04 ms** (**213.52 MB/s**, **3.85x speedup**) |
| `DFI3` Save & Compression | **42.11 ms** \| `10,300.20 KB -> 2,896.82 KB` (**-71.88%**, **3.56x compression**) |
| `DFI3` `mmap` Cold-Start Load | **9.15 ms** (dict + metadata + CRC32 verification, **0 postings decoded**) |
| Brute-Force BM25 (200 OR queries) | avg 2.184 ms, p95 2.309 ms \| evaluated 976,734 docs |
| **WAND Top-10** (200 OR queries) | **avg 0.212 ms, p95 0.326 ms** \| evaluated **100,994 docs** (**89.7% pruned**, **10.30x faster**) |

---

## DFI3 Binary Index Format

All fixed-width multi-byte integers and IEEE 754 `f64` values are encoded in **explicit little-endian** order; posting lists use **Delta + LEB128 Varint** encoding:

| Section | Layout |
| :--- | :--- |
| Header (44 bytes) | `magic[4] = "DFI3"`, `version: u32 (3)`, `flags: u32 (0)`, `doc_offset: u64`, `dict_offset: u64`, `postings_offset: u64`, `postings_size: u64` |
| Document Table | `doc_count: u32`, repeated `[id: u32, path_len: u32, path_utf8, word_count: u32, mtime_ns: i64, file_size: u64]` |
| Term Dictionary (sorted) | `term_count: u32`, repeated `[term_len: u32, term_utf8, file_offset: u64, byte_len: u32, df: u32, max_bm25: f64]` |
| Compressed Postings | Per term (`byte_len` bytes): `df` postings encoded as `[doc_id_delta: varint32, (tf<<1)\|diff_pos: varint64, (opt pos_count: varint32), pos_deltas...: varint32]` |
| Trailer (4 bytes) | `crc32: u32` (IEEE 802.3 checksum over Header + Documents + Dictionary + Postings) |

On `open_mapped`, `IndexStore` validates magic bytes, CRC32 integrity, section offset invariants, pre-allocation bounds on every count, unique document IDs, dictionary slice bounds, and finite non-negative `max_bm25` values. On-demand decoders validate varint overflow, strictly ascending `doc_id`, position bounds, and exact slice consumption.

---

## Project Layout

- `include/doc_finder/` — Public headers (`mapped_file.hpp`, `varint_codec.hpp`, `inverted_index.hpp`, `index_store.hpp`, `document_scanner.hpp`, `search_engine.hpp`, etc.)
- `src/core/` — `Tokenizer`, `QueryParser`, `DocumentScanner` (parallel sharded builder), `InvertedIndex` (BM25 + WAND + on-demand `mmap` decoder), `SnippetExtractor`, `SearchEngine`
- `src/infrastructure/` — `MappedFile` (Win32/POSIX RAII) & `IndexStore` (`DFI3` codec + slicing-by-8 CRC32 + atomic replacement)
- `src/app/` — CLI parser, JSON formatter, 10k-doc benchmark runner, Windows UTF-8 entry point
- `tests/` — 8 dependency-free CTest suites covering unit, Unicode paths, `DFI3` corruption/OOM fuzzing, `mmap` handle detach + overwrite, `--threads 1` vs `4` determinism, WAND vs Brute-Force 100% equivalence, and end-to-end CLI
- `assets/search-demo.png` — Real v2.0.0 terminal demonstration screenshot
- `.github/workflows/ci.yml` — Cross-platform CI matrix (Ubuntu GCC/Clang, Windows MSVC, macOS Clang)

## Exit Codes

- `0` — Success
- `1` — Invalid command or option
- `2` — Input directory missing or no readable documents
- `3` — Index missing, corrupted, checksum mismatch, or I/O error

## License

MIT License — see [LICENSE](LICENSE).
