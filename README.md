# doc_finder

[![CI](https://github.com/gdsgzdx/doc-finder/actions/workflows/ci.yml/badge.svg)](https://github.com/gdsgzdx/doc-finder/actions/workflows/ci.yml)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-blue.svg)](https://en.cppreference.com/w/cpp/17)
[![CMake](https://img.shields.io/badge/CMake-3.16%2B-064F8C.svg)](https://cmake.org/)
[![License: MIT](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)

**English** | [简体中文](README.zh-CN.md)

`doc_finder` is a fast, **zero-dependency C++17** local full-text search engine and CLI. It recursively scans Markdown and text documents, builds a persistent positional inverted index (`DFI2` with CRC32 verification), and ranks boolean, phrase, and bilingual (ASCII + CJK) queries with **Okapi BM25**.

---

## Features

- **Zero External Dependencies**: Pure C++17 standard library (`std::filesystem`, standard containers & streams) + CMake/CTest.
- **Okapi BM25 Ranking**: Smoothed non-negative IDF with term-frequency saturation (`k1 = 1.2`) and document-length normalization (`b = 0.75`).
- **Rich Query Language**: Implicit/explicit `AND`, `OR`, `NOT` / `-term` exclusion, parentheses `(...)`, and exact phrase matching `"exact phrase"` powered by positional posting lists.
- **UTF-8 & CJK Support**: Built-in UTF-8 decoder with overlapping CJK bigram tokenization (and single-character boundary preservation) for mixed English/Chinese corpora.
- **Highlighted Snippets & JSON Output**: Prints line numbers and UTF-8-safe `[highlighted]` excerpts by default, or structured `--json` output for scripting.
- **Incremental Indexing**: Tracks file `mtime` + size to skip unchanged files, update modified files, and prune deleted files while automatically skipping `.git`, `node_modules`, and `build*` directories.
- **Hardened Binary Persistence (`DFI2`)**: Explicit little-endian serialization, pre-allocation bounds validation against corrupted/crafted files, IEEE 802.3 CRC32 checksums, and safe Unicode-path replacement.
- **Built-in Benchmark (`bench`)**: Reproducible in-memory indexing, serialization, and query latency measurements.

---

## Architecture

```mermaid
flowchart LR
    Dir["Document Directory"] --> Scanner["DocumentScanner (Incremental + Ignore Rules)"]
    Scanner --> Tokenizer["UTF-8 / CJK Bigram Tokenizer"]
    Tokenizer --> Index["Positional InvertedIndex (Sorted Postings)"]
    Index <--> Store["IndexStore (DFI2 Little-Endian + CRC32)"]
    Query["CLI Query"] --> Parser["Boolean & Phrase QueryParser (AST)"]
    Parser --> Engine["SearchEngine (BM25 + Shortest-First Intersection)"]
    Index --> Engine
    Engine --> Snippet["SnippetExtractor (UTF-8 Safe Highlight)"]
    Snippet --> Output["CLI Output (Text / JSON)"]
```

---

## Quick Start

### Prerequisites

- CMake 3.16+
- Any C++17 compiler (MSVC, GCC, Clang, or MinGW-w64)

### Build & Test

**Windows (MSVC):**

```powershell
cmake -S . -B build -DDOC_FINDER_BUILD_TESTS=ON
cmake --build build --config Release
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

### 1. Index & Incremental Update

```bash
# Initial index (default extensions: .md, .txt; customize with --ext md,txt,cpp)
./build/doc_finder index examples/documents
# Indexed 6 document(s) (added: 6, updated: 0, unchanged: 0, removed: 0), 425 term(s) in 28.5 ms.

# Re-run to incrementally skip unchanged files (force full rebuild with --full)
./build/doc_finder index examples/documents
# Indexed 6 document(s) (added: 0, updated: 0, unchanged: 6, removed: 0), 425 term(s) in 3.7 ms.
```

### 2. Boolean, Phrase & Chinese Queries

```bash
# Boolean expression with exclusion and BM25 ranking
./build/doc_finder search "(bm25 OR crc32) -legacy" --limit 3
```

```text
1.1244	examples/documents/algorithms.md	bm25
  L3: Modern C++17 search engines combine an inverted index with Okapi [BM25] ranking to retrieve relevant documents in sub-millisecond time.
  L5: ## Why [BM25] Beats Naive TF-IDF
0.8292	examples/documents/notes.txt	crc32
  L7: ...es, and protects integrity with an IEEE 802.3 [CRC32] trailer.
0.5986	examples/documents/zh_performance.md	crc32
  L5: ...过为 DFI2 格式加入显式小端编码与 [CRC32] 校验和、全程使用 `std::filesystem::path` 处理 Unicode 路径，以及在增量...
```

```bash
# Exact phrase search (in PowerShell 5.1, escape inner quotes as '\"inverted index\"')
./build/doc_finder search '"inverted index"'

# Chinese full-text search
./build/doc_finder search "倒排索引"
```

```text
1.6874	examples/documents/zh_search_engine.md	倒排索引
  L1: # 本地全文检索与[倒排索引]架构
  L7: 1. **[倒排索引]与词位记录**：在倒排表中保存词频与词位置（positions），既能快速完成 BM25 相关性排序，又...
```

### 3. JSON Output, Stats & Clear

```bash
./build/doc_finder search "crc32" --json
./build/doc_finder search "bm25" --no-snippet
./build/doc_finder stats
./build/doc_finder stats --json
./build/doc_finder clear
```

```text
Documents: 6
Terms: 425
Total words: 541
Avg doc length: 90.17
Index size: 14250 bytes
```

---

## Benchmark

Run the built-in benchmark:

```bash
./build/doc_finder bench --docs 2000 --queries 200
```

Measured on Windows 11 (x64, MSVC 19.51 Release):

| Metric | Measured Result |
| :--- | :--- |
| Synthetic Corpus | 2,000 docs, 330,657 tokens (2.26 MB), 2,093 unique terms |
| Tokenization + Indexing | **44.19 ms** (**51.06 MB/s**) |
| DFI2 Save | **22.67 ms** (3,048.66 KB) |
| DFI2 Load (incl. CRC32 check) | **38.15 ms** |
| Search (200 mixed BM25/Boolean/Phrase/CJK queries) | **avg 0.705 ms**, **p95 0.889 ms** |

---

## DFI2 Binary Index Format

All multi-byte integers are serialized in **explicit little-endian** order:

| Section | Layout |
| :--- | :--- |
| Header (12 bytes) | `magic[4] = "DFI2"`, `version: u32 (2)`, `flags: u32 (0)` |
| Documents | `doc_count: u32`, repeated `[id: u32, path_len: u32, path_utf8, word_count: u32, mtime_ns: i64, file_size: u64]` |
| Postings (sorted terms) | `term_count: u32`, repeated `[term_len: u32, term_utf8, posting_count: u32, repeated [doc_id: u32, tf: u32, pos_count: u32, pos_0..n: u32]]` |
| Trailer (4 bytes) | `crc32: u32` (IEEE 802.3 checksum over Header + Documents + Postings) |

On load, `IndexStore` verifies magic bytes, CRC32 integrity, version/flags, pre-allocation bounds on all counts, unique document IDs, posting referential integrity, and exact EOF alignment.

---

## Project Layout

- `include/doc_finder/` — Public headers and data models
- `src/core/` — `Tokenizer`, `QueryParser`, `DocumentScanner`, `InvertedIndex`, `SnippetExtractor`, `SearchEngine`
- `src/infrastructure/` — `IndexStore` (`DFI2` serializer + CRC32)
- `src/app/` — CLI argument parser, JSON formatter, benchmark runner, Windows UTF-8 entry point
- `tests/` — 8 dependency-free CTest suites covering unit, Unicode path, corruption/fuzz, and end-to-end CLI scenarios
- `examples/documents/` — Ready-to-run bilingual Markdown & text corpus
- `.github/workflows/ci.yml` — Cross-platform CI matrix (Ubuntu GCC/Clang, Windows MSVC, macOS Clang)

## Exit Codes

- `0` — Success
- `1` — Invalid command or option
- `2` — Input directory missing or no readable documents
- `3` — Index missing, corrupted, checksum mismatch, or I/O error

## License

MIT License — see [LICENSE](LICENSE).
