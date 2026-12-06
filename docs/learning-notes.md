# Engineering & Architecture Notes

## Implemented Architecture

- **UTF-8 + CJK Bigram Tokenizer**: Zero-dependency UTF-8 decoder handling lowercase ASCII words, stop-word filtering, and overlapping CJK bigrams (with single-character boundary preservation).
- **Recursive & Incremental Scanner**: Uses `std::filesystem::recursive_directory_iterator` with automatic skip of `.git`, `node_modules`, and `build*` directories, plus `mtime_ns` + `file_size` change detection.
- **Positional Inverted Index & Okapi BM25**: Stores sorted posting lists with token positions, evaluates boolean ASTs (`AND`/`OR`/`NOT`/`-term`/parentheses) and exact phrases, and ranks with smoothed BM25 (`k1 = 1.2`, `b = 0.75`).
- **DFI2 Binary Store**: Explicit little-endian encoding, strict pre-allocation bounds validation against corrupted files, CRC32 checksum verification, and safe Unicode-path temporary-file replacement.
- **Snippet Extractor & CLI**: UTF-8-boundary-safe line excerpts with `[match]` highlights, JSON output (`--json`), and an in-memory `bench` command.
