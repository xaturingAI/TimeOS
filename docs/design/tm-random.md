# Design: the TimeOS kernel random generator (TmRandom)

Status: implemented 2026-11-13 (owner asked for "getrandom backed by a real
random source").

## What uses it

`getrandom` (318), reads of `/dev/urandom` and `/dev/random`, and the 16
`AT_RANDOM` bytes every new Linux program gets (libc uses them for stack
canaries and pointer guards). Writes to `/dev/urandom`/`/dev/random` are
mixed in, as on Linux (no entropy credit).

Before: `getrandom` used `RDRAND` directly and failed with `-ENOSYS` without
it; `/dev/urandom` returned bytes taken from one timer reading (nearly
constant); `AT_RANDOM` was built from timer values and a pointer. All three
were predictable.

## How it works

- **Core** (`ntoskrnl/tmabi/tmrandom_core.c`, no kernel dependencies):
  ChaCha20 (RFC 8439), BLAKE2s (RFC 7693), and a fast-key-erasure generator:
  each request runs ChaCha20 under the current key, the first 32 bytes of
  block 0 become the next key, the rest is output. A key never produces
  output twice and earlier output cannot be recomputed from the state.
- **Seeding** (`ntoskrnl/tmabi/tmrandom.c`): on first use, BLAKE2s over
  `RDSEED` and `RDRAND` output (when the CPU has them), system time,
  interrupt time, the performance counter, a stack address, and 4096 samples
  of CPU timing jitter (time-stamp-counter deltas around data-dependent
  memory work). The digest is mixed into the key. Every 5 minutes the same
  with 512 jitter samples.
- **Requests**: under a spin lock, the generator produces a 32-byte key for
  this request only; outside the lock that key expands into the output
  (ChaCha20 stream). Callable at or below `DISPATCH_LEVEL`.

## Limits

- Without `RDSEED`/`RDRAND` the seed rests on timing jitter and clocks, as
  Linux's jitter entropy does; there is no interrupt-timing pool yet.
- No entropy accounting: the generator is treated as ready from the first
  call (Linux's `getrandom` also never blocks once seeded at boot).
- No early-boot seed from the boot loader.

## Tests

`tests/host/tmrandom/run.sh`: ChaCha20 against OpenSSL, BLAKE2s against
Python's `hashlib`, generator properties. `tests/linux-abi/l9_sys.c`:
`getrandom` (flags, errors, bit balance), `/dev/urandom` (reads, writes),
`AT_RANDOM` present; `run.sh` runs `l9sys.exe atrandom` twice and checks the
two programs got different `AT_RANDOM` bytes.
