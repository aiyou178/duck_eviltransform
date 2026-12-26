# Third-party sources

| Source | Version | Used for | License |
|---|---|---|---|
| [aiyou178/pg_eviltransform](https://github.com/aiyou178/pg_eviltransform/tree/3fbab27c554f027b8eac462bc392169f1928802e) | 0.1.0, `3fbab27c554f027b8eac462bc392169f1928802e` | Coordinate math, region tables, EWKB traversal and weighted Jenks adapted to C++ | MIT, see LICENSE |
| [DuckDB](https://github.com/duckdb/duckdb/tree/v1.4.0/src/include) | v1.4.0 headers, stable API v1.2.0 | vendored `duckdb.h`, `duckdb_extension.h` | MIT, see third_party/duckdb/LICENSE |
| [DuckDB extension-ci-tools](https://github.com/duckdb/extension-ci-tools/blob/main/scripts/append_extension_metadata.py) | metadata format retrieved 2026-10-22 | `scripts/append_metadata.py` footer writer | MIT, see third_party/duckdb/LICENSE |

Coordinate formulas are credited upstream to [googollee/eviltransform](https://github.com/googollee/eviltransform).
Region tables in `src/china_bounds.hpp` come from upstream `src/china_bounds.rs`, derived from public-domain Natural Earth 10m data with upstream border and island supplements.
The PostgreSQL-only regex SQL comparison implementation is not included in this port.
