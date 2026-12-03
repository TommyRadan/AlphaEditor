<!-- One PR per issue or sub-issue. Keep the headings; replace the hints. -->

## Summary

<!-- What changes and why, in a few sentences. -->

Closes TommyRadan/AlphaEngine#<!-- issue number; use "Refs" for an earlier PR of a split issue -->

## Verification

<!-- What was run, and what it showed. -->

- [ ] `scripts/check.sh`: SPDX lines, clang-format, the build, clang-tidy, the unit tests, and the editor's smoke runs with validation and with synchronization validation, in play mode and in the Assets panel
- [ ] `scripts/check.sh --projects`, if the change reaches what a project's content exercises
- [ ] CI green, including the Windows (MSVC) and macOS builds

## Equivalence

<!-- For a behaviour change: what stays the same, and the evidence. Write "n/a" otherwise. -->

## Out of scope

<!-- Anything noticed but deliberately left out, with an issue number where there is one. -->
