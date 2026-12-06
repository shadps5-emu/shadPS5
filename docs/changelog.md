# Changelog

## 2026-12-06

* Excluded PS5 dynamic and no-access loader segments from reported module segments and changed
segment overflow to a warning.
* Skipped missing SELF library-version data without reporting a read error.
* Kept the original primary TLS allocation when another initial thread allocates TLS.
* Clarified power-of-two alignment expressions without changing their behavior.

