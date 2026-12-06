# Query Syntax Guide

`doc_finder` supports rich local full-text queries:

- Implicit AND: `bm25 ranking` matches documents containing both terms.
- Boolean OR: `bm25 OR crc32` matches documents containing either term.
- Exclusion (NOT / `-`): `index -legacy` excludes documents mentioning legacy systems.
- Exact phrase search: `"inverted index"` checks contiguous token positions in the posting list.
- Parentheses: `(cpp17 OR cmake) AND -legacy` controls operator precedence.
