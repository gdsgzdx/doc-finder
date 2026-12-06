# doc_finder

[![CI](https://github.com/gdsgzdx/doc-finder/actions/workflows/ci.yml/badge.svg)](https://github.com/gdsgzdx/doc-finder/actions/workflows/ci.yml)
[![Version](https://img.shields.io/badge/version-2.0.0-brightgreen.svg)](https://github.com/gdsgzdx/doc-finder/releases/tag/v2.0.0)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-blue.svg)](https://en.cppreference.com/w/cpp/17)
[![CMake](https://img.shields.io/badge/CMake-3.16%2B-064F8C.svg)](https://cmake.org/)
[![License: MIT](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)

[English](README.md) | **简体中文**

`doc_finder` 是一个**零第三方依赖、纯 C++17** 编写的本地全文检索引擎与命令行工具。**v2.0.0** 完成三大核心内核升级：**`DFI3` Delta+Varint 倒排压缩与跨平台 `mmap` 按需解码**、**`std::thread` 多线程确定性并行建索引**、以及 **WAND Top-K 动态剪枝**——在 10,000 篇文档基准下实现 **71.9% 体积压缩（3.56x）**、**3.85x 多线程建索引加速**、**~9 ms 冷启动加载**，以及 **10.3x WAND Top-K 加速**（与全量暴力 BM25 排序 **100% 完全等价**）。

![doc_finder search demo](assets/search-demo.png)

---

## 核心特性

- **零外部依赖**：纯 C++17 标准库（`std::filesystem`、`std::thread`、标准容器）+ 跨平台原生系统内存映射（Windows `CreateFileMappingW + MapViewOfFile` / POSIX `mmap`）+ CMake/CTest，开箱即编译。
- **`DFI3` 压缩格式 + `mmap` 按需读取**：
  - 倒排表中的有序 `doc_id` 与词位 `positions` 采用 **Delta 差值 + LEB128 Varint** 压缩，相比未压缩定长格式体积缩小 **~72%（3.56x）**。
  - 查询时通过零依赖 RAII `MappedFile` 映射索引文件，冷启动仅解析文档元数据与词典区 `(term -> file_offset, byte_len, df, max_bm25)`（**0 条倒排表被提前反序列化**），仅对命中词项按需解码。
  - 保留显式小端编解码、Slicing-by-8 高速 IEEE 802.3 CRC32 校验与防畸形文件 OOM 边界校验；增量更新重写前自动释放 Windows `mmap` 映射句柄再做 `.tmp`/`.bak` 原子替换。
- **多线程确定性并行建索引（`--threads <N>`）**：
  - 使用 `std::thread` 分片并行完成文件读取、UTF-8/CJK 分词与无锁局部倒排块（`IndexShard`）构建，主线程按固定 `doc_id` 顺序确定性归并。
  - 经回归测试验证，`--threads 1` 与 `--threads 4` 生成的 `DFI3` 索引文件**逐字节一致**、查询排序与得分 **100% 确定性一致**。
- **WAND Top-K 剪枝（100% 等价保证）**：
  - 基于 `DFI3` 词典预存的 `max_bm25` 上界实现经典 **WAND（Weak AND）** Top-K 剪枝与指数跳跃（Galloping Search），在多词 `OR` / 自由词 Top-K 检索中跳过 **~89.7%** 的低分候选文档，加速 **10.3x**。
  - 复杂 `AND` / `NOT` / 精确 `"短语"` 查询继续走精准词位 AST 求交路径；内置回归测试强制验证 WAND 与全量暴力 BM25 结果顺序与得分 **100% 一致**。
- **Okapi BM25、中英混合检索与高亮摘要**：
  - 非负平滑 IDF（`k1 = 1.2`、`b = 0.75`），支持隐式/显式 `AND`、`OR`、`NOT`/`-term`、`(...)`、精确短语匹配、CJK 重叠 Bigram 中文检索、UTF-8 安全 `[高亮]` 行片段、`--json` 输出及内置 10,000 篇文档 `bench`。

---

## v2.0.0 架构概览

```mermaid
flowchart LR
    Dir["文档目录"] --> Scanner["DocumentScanner\n（增量扫描与目录忽略）"]
    Scanner --> Workers["std::thread 分片并行\n（并行读盘 + UTF-8/CJK 分词\n+ 无锁局部倒排块）"]
    Workers --> Merge["主线程按固定 doc_id 顺序\n确定性归并（InvertedIndex）"]
    Merge --> Save["DFI3 编码器\n（Delta + LEB128 Varint\n+ max_bm25 + CRC32）"]
    Save --> Disk[("index.bin (DFI3)")]
    Disk --> MMap["RAII MappedFile\n（Win32 MapViewOfFile / POSIX mmap）\n仅映射文档表与词典区"]
    Query["CLI 查询语句"] --> Parser["布尔与短语\nQueryParser（AST）"]
    Parser --> Dispatch{"纯 OR / 自由词\nTop-K 查询？"}
    Dispatch -- 是 --> WAND["WAND Top-K 剪枝\n（max_bm25 上界 + 跳跃推进\n+ 按需轻量解码）"]
    Dispatch -- 否 --> AST["精准 AST 求值\n（AND / NOT / 词位短语\n+ 按需解码）"]
    MMap --> WAND
    MMap --> AST
    WAND --> Snippet["SnippetExtractor\n（UTF-8 安全高亮摘要）"]
    AST --> Snippet
    Snippet --> Output["终端输出（文本 / JSON）"]
```

### 多线程并行建索引与 WAND 原理简述

1. **多线程确定性建索引**：`DocumentScanner` 先将扫描路径按字典序排序并等分为连续分片，每个 `std::thread` 独立读盘、分词并构建局部 `IndexShard`（全程无锁竞争）；随后主线程按固定分片顺序重映射连续 `doc_id` 并顺序归并，由于各分片 `doc_id` 严格递增，倒排表可直接 `O(1)` 摊还追加且无需重新排序。
2. **WAND Top-K 剪枝**：`DFI3` 词典为每个词项预存其倒排表中的精确最高得分 `max_bm25`。执行多词 `OR` Top-K 检索时，算法按当前 `doc_id` 对游标排序，累加词项上界直至找到使累计上界达到当前第 K 名阈值的 Pivot 词项；位于 Pivot 之前的所有文档从数学上不可能进入 Top-K，直接通过指数跳跃（Galloping Search）跳过而不做 BM25 计算。

---

## 快速构建与测试

### 环境要求

- CMake 3.16 及以上
- 任意支持 C++17 的编译器（MSVC、GCC、Clang、MinGW-w64）

### 编译并运行测试

**Windows（MSVC）：**

```powershell
cmake -S . -B build -DDOC_FINDER_BUILD_TESTS=ON
cmake --build build --config Release --parallel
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

### 1. 多线程建索引与增量更新

```powershell
# 首次多线程建索引（--threads 默认按 CPU 核心数自动选择）
.\build\Release\doc_finder.exe index examples\documents --threads 4
# Indexed 6 document(s) (added: 6, updated: 0, unchanged: 0, removed: 0), 425 term(s) using 4 thread(s) in 5.5 ms.

# 再次执行自动增量跳过未改文件（无需解码倒排表或重写磁盘）
.\build\Release\doc_finder.exe index examples\documents
# Indexed 6 document(s) (added: 0, updated: 0, unchanged: 6, removed: 0), 425 term(s) using 6 thread(s) in 1.5 ms.
```

### 2. 布尔查询、短语查询与中文检索

```powershell
# 布尔组合与排除（BM25 排序 + 命中行高亮）
.\build\Release\doc_finder.exe search "(bm25 OR crc32) -legacy" --limit 2

# 精确短语查询（Bash 下为 '"inverted index"'）
.\build\Release\doc_finder.exe search '"inverted index"' --limit 2

# 中文全文检索
.\build\Release\doc_finder.exe search "倒排索引" --limit 2
```

### 3. JSON 输出、统计与清理

```powershell
.\build\Release\doc_finder.exe search "crc32" --json
.\build\Release\doc_finder.exe search "bm25" --no-snippet
.\build\Release\doc_finder.exe stats
.\build\Release\doc_finder.exe stats --json
.\build\Release\doc_finder.exe clear
```

---

## 实测性能基准（10,000 篇文档）

运行内置基准测试命令：

```powershell
.\build\Release\doc_finder.exe bench --docs 10000 --queries 200 --threads 8
```

在 Windows 11（x64，MSVC 19.51 Release）上的实测数据：

| 指标 | 实测数据 |
| :--- | :--- |
| 合成语料规模 | **10,000 篇文档**，1,378,029 词元（9.19 MB），10,124 唯一词项 |
| 单线程建索引（`1T`） | 165.87 ms（55.40 MB/s） |
| 多线程并行建索引（`8T`） | **43.04 ms**（**213.52 MB/s**，**3.85x 加速**） |
| `DFI3` 压缩写入 | **42.11 ms** \| `10,300.20 KB -> 2,896.82 KB`（**压缩率 -71.88%**，**3.56x 压缩比**） |
| `DFI3` `mmap` 冷启动加载 | **9.15 ms**（仅映射词典与文档元数据 + CRC32 校验，**0 条倒排表解码**） |
| 暴力 BM25（200 次多词 OR 查询） | 平均 2.184 ms，P95 2.309 ms \| 评估 976,734 篇文档 |
| **WAND Top-10**（200 次多词 OR 查询） | **平均 0.212 ms，P95 0.326 ms** \| 仅评估 **100,994 篇文档**（**89.7% 剪枝跳过**，**10.30x 加速**） |

---

## DFI3 二进制索引格式

所有定长多字节整数与 IEEE 754 `f64` 均采用**显式小端序（Little-Endian）**编解码，倒排表采用 **Delta 差值 + LEB128 Varint** 编码：

| 区块 | 字段结构 |
| :--- | :--- |
| 文件头（44 字节） | `magic[4] = "DFI3"`，`version: u32 (3)`，`flags: u32 (0)`，`doc_offset: u64`，`dict_offset: u64`，`postings_offset: u64`，`postings_size: u64` |
| 文档表 | `doc_count: u32`，重复 `[id: u32, path_len: u32, path_utf8, word_count: u32, mtime_ns: i64, file_size: u64]` |
| 词典区（按词项排序） | `term_count: u32`，重复 `[term_len: u32, term_utf8, file_offset: u64, byte_len: u32, df: u32, max_bm25: f64]` |
| 压缩倒排区 | 每词项占 `byte_len` 字节，连续编码 `df` 条：`[doc_id_delta: varint32, (tf<<1)\|diff_pos: varint64, (可选 pos_count: varint32), pos_deltas...: varint32]` |
| 校验尾（4 字节） | `crc32: u32`（覆盖文件头 + 文档表 + 词典区 + 压缩倒排区的 IEEE 802.3 CRC32 校验和） |

`open_mapped` 加载时严格校验魔数、CRC32、区块偏移合法性、所有计数预分配上界（防损坏文件 OOM）、文档 ID 唯一性、词典切片边界与 `max_bm25` 合法性；按需解码时严格检查 Varint 溢出、`doc_id` 严格递增与切片尾对齐。

---

## 目录结构

- `include/doc_finder/`：公开头文件（含 `mapped_file.hpp`、`varint_codec.hpp`、`inverted_index.hpp`、`index_store.hpp`、`document_scanner.hpp`、`search_engine.hpp` 等）
- `src/core/`：`Tokenizer`、`QueryParser`、`DocumentScanner`（多线程分片建索引）、`InvertedIndex`（BM25 + WAND + 按需 `mmap` 解码）、`SnippetExtractor`、`SearchEngine`
- `src/infrastructure/`：`MappedFile`（Win32/POSIX RAII）与 `IndexStore`（`DFI3` 编解码 + Slicing-by-8 CRC32 + 原子替换）
- `src/app/`：CLI 解析、JSON 格式化、10,000 篇文档 Benchmark 与 Windows UTF-8 入口适配
- `tests/`：8 组零依赖 CTest 测试（覆盖中文路径、DFI3 损坏/防 OOM、`mmap` 句柄释放与重写、`--threads 1` vs `4` 确定性、WAND 与暴力 BM25 100% 等价性与端到端 CLI）
- `assets/search-demo.png`：基于 v2.0.0 真实运行输出的终端演示截图
- `.github/workflows/ci.yml`：Ubuntu（GCC/Clang）+ Windows（MSVC）+ macOS（Clang）4 路 CI

## 退出码

- `0`：成功
- `1`：命令或参数错误
- `2`：输入目录不存在或无可读文档
- `3`：索引不存在、损坏、校验失败或读写错误

## 开源协议

MIT License — 详见 [LICENSE](LICENSE)。
