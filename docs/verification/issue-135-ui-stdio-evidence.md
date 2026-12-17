# Issue #135 detached UI stdio evidence

This records the Windows investigation summary provided by the issue
implementer. The original process transcripts and file-only tracer output were
not found in the issue, branch history, or checked-in tests, so these results
are reported evidence rather than an independently repeatable reproduction.

## Reported observations

- Before the UI stdio change, detached UI runs using inherited stdio exited with
  code 1 in 3/3 attempts.
- A separate file-only trace observed one Vite `console.log` call reaching
  `SyncWriteStream._write` and failing with `EBADF`. In that run,
  `stderrTTY=false` and `fstat(2)` returned `EISDIR`.
- After routing detached UI stdout and stderr through pipes, the UI reached
  readiness in 2/2 attempts.

These observations support the pipe change but do not establish the exact OS
mechanism: the single `EBADF` trace and `EISDIR` result do not by themselves
prove why the inherited handle failed. The small before/after sample is not a
controlled reliability measurement.

## Checked-in coverage and limits

`pipes detached UI output and forwards its stdout and stderr` uses a fake child
to check the spawn configuration and forwarding. The real Vite+ launcher test
uses an actual UI process with a synthetic host, but does not intentionally
restore inherited stdio to reproduce the original failure. A separate
real-child regression test verifies that stdout and stderr from a detached
child reach the serve output handlers through captured streams. None of these
tests reproduces the original `SyncWriteStream._write` `EBADF` on the inherited
Windows handle.

The precise original failure therefore remains unrepeatable from checked-in
artifacts. The evidence supports keeping the pipe-based output path; it does
not justify claiming a fully isolated root-cause reproduction.
