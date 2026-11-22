---
name: "SentinelSender"
language_version: 20
compiler: "gcc"
domain: "application"
exclude_topics: []
exclude_ids: []
replace_ids: []
---

# Project policy overlay

Use the neutral adapter and the canonical C++20 / GCC / application profile. The package source is pinned to `50c974060401916ad8a3dacc658496fb2295f453`. The lock records the selected corpus and generated output format. Keep project decisions in `context/` and apply the canonical policy entries without exclusions or replacements.

The [migration plan](https://github.com/qprime/SentinelSender/blob/main/docs/cpp-migration.md#policy-compiler-adoption) describes installation, regeneration, and upgrades.
