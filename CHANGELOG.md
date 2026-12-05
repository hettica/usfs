# Changelog

## v0.1.0-alpha — 2026-10-23

- Published the first alpha of USFS, a 64-bit AIX filesystem kernel extension
  and userspace client library, with RPM packaging and example filesystems.
- Added AIX tracing, automated tests, coverage collection, and an initial
  performance test.
- Hardened filesystem operations, device validation, temporary storage, and
  access permissions; improved test and package reliability.
- Documented unsupported operations and known limitations. This alpha is for
  testing and is not intended for production or in-place upgrades.

## v0.2.0-beta — 2026-12-06

- Improved safety and reliability when reloading USFS.
- Added configurable kernel request memory limits and memory usage reporting.
- Fixed an issue with running executables from USFS filesystems and added
  support for record locking.
- Improved `usfsctl` output, expanded test coverage, and fixed test races and
  issues reported by static analysis.
