# Algorithms & Search Ranking

Modern C++17 search engines combine an inverted index with Okapi BM25 ranking to retrieve relevant documents in sub-millisecond time.

## Why BM25 Beats Naive TF-IDF

Unlike naive TF-IDF, BM25 applies term-frequency saturation (k1 = 1.2) and document length normalization (b = 0.75). Even when a query term appears in every document, Lucene-style smoothed IDF keeps scores strictly positive.

## Posting List Intersection

Sorting query posting lists by ascending length allows two-pointer intersection to prune candidates early, avoiding hash-table rebuilds on every query.
