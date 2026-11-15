# LinuxBase

Linux programs that TimeOS can put into its Linux root: busybox now, later
the GNU core utilities, bash and other packages.

Only **recipes** live here. Binaries and source archives are downloaded at
build time into the build folder (`output-*`, ignored by git) and never
committed (AGENTS.md section 2, rule 8).

```
LinuxBase/
  fetch.sh                      download a package, check every checksum
  applications/
    <package>/package.conf      version, licence, files with sha256 and url
```

`package.conf` format (one item per line, `#` comments):

```
NAME busybox
VERSION 1.35.0
LICENSE GPL-2.0-only
FILE <role> <file name> <sha256> <url>
```

Roles: `binary` (the program that runs), `source` (what it was built from),
`config` (its build configuration). Every package that ships a binary also
lists its source, because the licences of most Linux programs (GPL) require
the source to go with the binary. Each package is logged in
`docs/THIRD_PARTY.md`.

## Use

```
LinuxBase/fetch.sh busybox
cmake -DTM_BUSYBOX_BINARY=$PWD/output-Clang-amd64-debug/linuxbase/busybox-1.35.0/busybox output-Clang-amd64-debug
ninja -C output-Clang-amd64-debug bootcd
```

The image then has `/bin/busybox` (made into `/bin/sh`, `/bin/ls`, ... by the
Dinit service `busybox-install`) and the busybox source and configuration in
`\Windows\TimeOS\linux\src\busybox\`.

### Dynamically linked busybox with musl's loader

```
LinuxBase/fetch.sh busybox
LinuxBase/build-busybox-dynamic.sh output-Clang-amd64-debug/linuxbase/busybox-dynamic
D=$PWD/output-Clang-amd64-debug/linuxbase/busybox-dynamic
cmake -DTM_BUSYBOX_BINARY=$D/busybox -DTM_MUSL_LOADER=$D/ld-musl-x86_64.so.1 output-Clang-amd64-debug
ninja -C output-Clang-amd64-debug bootcd
```

The script needs `musl-gcc`. The image then also has
`/lib/ld-musl-x86_64.so.1` (musl's `libc.so`), so any program linked
dynamically against musl runs from the Linux root, and musl's `COPYRIGHT` in
`\Windows\TimeOS\linux\src\musl\`. The build refuses a dynamic busybox
without `TM_MUSL_LOADER`, and one linked against glibc (its loader cannot be
shipped yet).

## What is next (proposal, owner to decide)

- More packages: GNU coreutils, bash, util-linux. These have no official
  static x86-64 binaries, so they must be **built**: a recipe would gain a
  `BUILD` step (static, musl or glibc), run on the build host like Dinit
  (`boot/tminit/build-dinit.sh`).
- One generic build option instead of one per package (for example
  `TM_LINUXBASE_PACKAGES="busybox;coreutils"`), and the install place moving
  to the Layout E store (`/Software/<Name>/<Version>-linux-x64/`) once that
  exists on disk.
- Dynamic programs: musl's loader can be shipped (`TM_MUSL_LOADER`); glibc's
  loader and `libc.so.6` are not yet.
