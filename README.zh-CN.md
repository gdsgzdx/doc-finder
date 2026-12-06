# doc_finder

[![CI](https://github.com/gdsgzdx/doc-finder/actions/workflows/ci.yml/badge.svg)](https://github.com/gdsgzdx/doc-finder/actions/workflows/ci.yml)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-blue.svg)](https://en.cppreference.com/w/cpp/17)
[![CMake](https://img.shields.io/badge/CMake-3.16%2B-064F8C.svg)](https://cmake.org/)
[![License: MIT](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)

[English](README.md) | **简体中文**

`doc_finder` 是一个**零第三方依赖、纯 C++17** 编写的本地全文检索工具与引擎库。它递归扫描 Markdown/纯文本文件，构建带词位信息的倒排索引并持久化为 `DFI2`（含 CRC32 校验）二进制文件，支持 **Okapi BM25 相关性排序**、布尔与短语查询、中英文混合检索、命中片段高亮及增量索引更新。

---

## 核心特性

- **零外部依赖**：仅依赖 C++17 标准库（`std::filesystem`、标准容器与流）及 CMake/CTest，跨平台开箱即编译。
- **Okapi BM25 相关性排序**：采用非负平滑 IDF、词频饱和（`k1 = 1.2`）与文档长度归一化（`b = 0.75`），避免全文档命中高频词得 0 分。
- **丰富的查询语法**：支持隐式/显式 `AND`、`OR`、`NOT` / `-term` 排除、括号 `(...)` 及基于词位（positions）的精确短语匹配 `"exact phrase"`。
- **UTF-8 与中文检索**：内置 UTF-8 解码器，支持英文小写归一化、停用词过滤与 CJK 重叠 Bigram 切词（保留单字边界），无缝检索中英混合文档。
- **上下文摘要高亮与 JSON 输出**：检索结果默认附带行号与 UTF-8 边界安全的 `[高亮]` 片段，并提供 `--json` 结构化输出。
- **增量索引更新**：记录文件 `mtime` 与大小，重复执行 `index` 自动跳过未改文件、更新变更文件、清理已删文件；自动忽略 `.git`、`node_modules`、`build*` 等目录，支持 `--ext` 自定义扩展名。
- **高可靠 `DFI2` 二进制持久化**：显式小端编解码、防畸形文件 OOM 的预分配边界校验、IEEE 802.3 CRC32 校验和，以及兼容 Windows 中文/Unicode 路径的安全临时文件替换。
- **内置基准测试（`bench`）**：一键复现内存索引吞吐、DFI2 读写与混合查询延迟。

---

## 架构概览

```mermaid
flowchart LR
    Dir["文档目录"] --> Scanner["DocumentScanner（增量扫描与目录忽略）"]
    Scanner --> Tokenizer["UTF-8 / CJK Bigram 分词器"]
    Tokenizer --> Index["词位倒排索引 InvertedIndex（有序倒排表）"]
    Index <--> Store["IndexStore（DFI2 小端编码 + CRC32）"]
    Query["CLI 查询语句"] --> Parser["布尔与短语 QueryParser（AST）"]
    Parser --> Engine["SearchEngine（BM25 + 最短列表优先求交）"]
    Index --> Engine
    Engine --> Snippet["SnippetExtractor（UTF-8 安全高亮摘要）"]
    Snippet --> Output["终端输出（文本 / JSON）"]
```

---

## 快速构建与测试

### 环境要求

- CMake 3.16 及以上
- 任意支持 C++17 的编译器（MSVC、GCC、Clang、MinGW-w64）

### 编译并运行测试

**Windows（MSVC）：**

```powershell
cmake -S . -B build -DDOC_FINDER_BUILD_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

**Linux / macOS（GCC / Clang）：**

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DDOC_FINDER_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

**Windows（MinGW-w64 / MSYS2）：**

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release -DDOC_FINDER_BUILD_TESTS=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

---

## 使用示例与实测输出

默认索引路径为 `.doc_finder/index.bin`，可通过 `--store <path>` 指定。

### 1. 首次建索引与增量更新

```powershell
# 首次索引（默认处理 .md/.txt，可用 --ext md,txt,cpp 自定义扩展名）
.\build\Release\doc_finder.exe index examples\documents
# Indexed 6 document(s) (added: 6, updated: 0, unchanged: 0, removed: 0), 425 term(s) in 28.5 ms.

# 再次执行自动增量跳过未改文件（加 --full 强制全量重建）
.\build\Release\doc_finder.exe index examples\documents
# Indexed 6 document(s) (added: 0, updated: 0, unchanged: 6, removed: 0), 425 term(s) in 3.7 ms.
```

### 2. 布尔查询、短语查询与中文检索

```powershell
# 布尔组合与排除（BM25 排序 + 命中行高亮）
.\build\Release\doc_finder.exe search "(bm25 OR crc32) -legacy" --limit 3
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

```powershell
# 精确短语查询（PowerShell 5.1 传双引号需写作 '\"inverted index\"'，Bash 为 '"inverted index"'）
.\build\Release\doc_finder.exe search '\"inverted index\"'

# 中文检索
.\build\Release\doc_finder.exe search "倒排索引"
```

```text
1.6874	examples/documents/zh_search_engine.md	倒排索引
  L1: # 本地全文检索与[倒排索引]架构
  L7: 1. **[倒排索引]与词位记录**：在倒排表中保存词频与词位置（positions），既能快速完成 BM25 相关性排序，又...
```

### 3. JSON 输出、统计与清理

```powershell
.\build\Release\doc_finder.exe search "crc32" --json
.\build\Release\doc_finder.exe search "bm25" --no-snippet
.\build\Release\doc_finder.exe stats
.\build\Release\doc_finder.exe stats --json
.\build\Release\doc_finder.exe clear
```

```text
Documents: 6
Terms: 425
Total words: 541
Avg doc length: 90.17
Index size: 14250 bytes
```

---

## 实测性能基准

运行内置基准测试命令：

```powershell
.\build\Release\doc_finder.exe bench --docs 2000 --queries 200
```

在 Windows 11（x64，MSVC 19.51 Release）上的实测结果：

| 指标 | 实测数据 |
| :--- | :--- |
| 合成中英混合语料 | 2,000 篇文档，330,657 词元（2.26 MB），2,093 唯一词项 |
| 分词 + 倒排索引构建 | **44.19 ms**（**51.06 MB/s**） |
| DFI2 写入磁盘 | **22.67 ms**（3,048.66 KB） |
| DFI2 加载（含 CRC32 全量校验） | **38.15 ms** |
| 混合检索（200 次 BM25/布尔/短语/中文查询） | **平均 0.705 ms**，**P95 0.889 ms** |

---

## DFI2 二进制索引格式

所有多字节整数均按**显式小端序（Little-Endian）**编解码：

| 区块 | 字段结构 |
| :--- | :--- |
| 文件头（12 字节） | `magic[4] = "DFI2"`，`version: u32 (2)`，`flags: u32 (0)` |
| 文档表 | `doc_count: u32`，重复 `[id: u32, path_len: u32, path_utf8, word_count: u32, mtime_ns: i64, file_size: u64]` |
| 倒排表（按词项排序） | `term_count: u32`，重复 `[term_len: u32, term_utf8, posting_count: u32, 重复 [doc_id: u32, tf: u32, pos_count: u32, pos_0..n: u32]]` |
| 校验尾（4 字节） | `crc32: u32`（覆盖文件头 + 文档表 + 倒排表的 IEEE 802.3 CRC32 校验和） |

加载时严格校验魔数、CRC32、版本号、所有计数预分配上界（防损坏文件 OOM）、文档 ID 唯一性、倒排引用合法性与文件尾对齐。

---

## 目录结构

- `include/doc_finder/`：公开接口与数据模型
- `src/core/`：`Tokenizer`、`QueryParser`、`DocumentScanner`、`InvertedIndex`、`SnippetExtractor`、`SearchEngine`
- `src/infrastructure/`：`IndexStore`（`DFI2` 序列化与 CRC32 校验）
- `src/app/`：CLI 解析、JSON 格式化、内置 Benchmark 与 Windows UTF-8 入口适配
- `tests/`：8 组零依赖 CTest 测试（含中文路径、损坏索引防护、布尔/短语/BM25 与端到端 CLI 测试）
- `examples/documents/`：可直接上手体验的中英文混合演示语料
- `.github/workflows/ci.yml`：Ubuntu（GCC/Clang）+ Windows（MSVC）+ macOS（Clang）三平台 CI

## 退出码

- `0`：成功
- `1`：命令或参数错误
- `2`：输入目录不存在或无可读文档
- `3`：索引不存在、损坏、校验失败或读写错误

## 开源协议

MIT License — 详见 [LICENSE](LICENSE)。
