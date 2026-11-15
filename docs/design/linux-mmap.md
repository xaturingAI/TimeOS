# Design: Linux memory mappings, shared memory, shared futexes

Status: **approved by the owner on 2026-11-13**, with these decisions:
4 KB mappings are built from placeholders, with no change to NT behaviour
(question 1); the two NVS additions are approved (question 2) and done, see
section 7; the order of section 4 stands. AGENTS.md lists "memory
granularity and `mmap` semantics" as a hard subsystem, and
`ntoskrnl/AGENTS.md` requires memory-manager changes to go into NVS with
host-native regression tests first (`submodules/host-tests/mmcc/nvs/`).

Why now: shared futexes between processes need shared memory, and step 3 of
the agreed order (dynamically linked busybox, then glibc programs) needs
`mmap` to behave like Linux in the ways a dynamic loader relies on.

## 1. What there is today (`case 9` in `tmabi_linux.c`)

| Linux | TimeOS today | Problem |
|---|---|---|
| `MAP_PRIVATE \| MAP_ANONYMOUS` | `ZwAllocateVirtualMemory` | fine for simple use |
| `MAP_SHARED \| MAP_ANONYMOUS` | the same private allocation | **not shared after fork** (parent/child each get a copy) |
| file `MAP_PRIVATE` | allocate, then read the file into it | works; reads move the open file's position (bug); no sharing of library pages between processes |
| file `MAP_SHARED` | the same copy | **writes never reach the file**, other mappings never see them |
| `MAP_FIXED` over an existing mapping | allocation fails or lands elsewhere | **dynamic loaders depend on this** |
| addresses and sizes | NT reserves in 64 KB units | Linux maps in 4 KB pages; a 4 KB `munmap` in the middle of a region is normal |
| `memfd_create`, `shm_open` (`/dev/shm`), SysV `shmget` | missing | needed by Wayland (buffers are passed as memfds), PulseAudio/PipeWire, X11 MIT-SHM, Chromium |
| `futex` without `FUTEX_PRIVATE_FLAG` | keyed by (process, address) | does not work between processes |
| `/proc/self/maps` | missing | read by glibc, sanitizers, many programs |

## 2. What NVS already gives (checked 2026-11-13)

- **Sections** (page-file backed, `SEC_COMMIT`) mapped into several
  processes: real shared memory.
- **Fork keeps section views shared**: `MiCloneAddressSpace`
  (`nvs/proc/clone.c`) copies private memory copy-on-write and maps every
  view whose `Inherit` flag is set onto the same segment in the child. A
  `MAP_SHARED` region built as a section view therefore stays shared across
  `fork` with no extra code.
- **Placeholders** (the Windows 10 `VirtualAlloc2`/`MapViewOfFile3` model):
  reserve a range as a placeholder, split it (`MEM_PRESERVE_PLACEHOLDER`),
  replace part of it with a private allocation or a section view at any
  4 KB-aligned address (`MEM_REPLACE_PLACEHOLDER`), unmap back to a
  placeholder, coalesce. This is the NT way of getting page-granular,
  replace-in-place mappings.
- Limit: a view's **section offset** must be 64 KB aligned
  (`MiMapViewOfSegment`). Linux allows any page-aligned offset.

## 3. Proposal

### 3.1 A Linux mapping table per process

`TM_LINUX_PROCESS_DATA` gets an ordered list of mappings (a "VMA" list):
start, end, protection, flags, backing (private, a section and offset, a
file and offset), name for `/proc/self/maps`. Every `mmap`, `munmap`,
`mprotect`, `mremap`, `brk` goes through it. It is the source of truth for
`/proc/self/maps` and for splitting and merging; NVS remains the source of
truth for the pages.

### 3.2 Page granularity with placeholders

Each Linux mapping is a placeholder-replaced range:

- `mmap` without `MAP_FIXED`: reserve a 64 KB-rounded placeholder, split
  off the exact 4 KB-rounded range, replace it with the backing; the rest
  stays placeholder, available to later mappings.
- `MAP_FIXED`: unmap what is in the range back to placeholders (splitting
  mappings at the edges), then replace. This is what `ld.so` does to lay
  out a library inside one reserved span.
- `munmap` of part of a mapping: split, unmap to placeholder; coalesce free
  neighbours.
- `mprotect`: per page, as today.

Decided (2026-11-13): placeholders. The owner asked for the NVS switch only
if it were better or faster. It is neither: a granularity switch changes
where a reservation may start, but Linux also needs holes cut into a
mapping and mappings laid over existing ones (`MAP_FIXED`), which in NT's
model only placeholders can do, so the switch would come on top of
placeholders, not instead of them. Both are operations on the same VAD
tree, so there is no speed difference. NT processes keep the 64 KB rule.

### 3.3 Shared memory

- `MAP_SHARED | MAP_ANONYMOUS`: a page-file section, mapped with
  `Inherit = TRUE`. Shared with forked children automatically (section 2).
- `memfd_create`, `shm_open` (files in `/dev/shm`), SysV `shmget`/`shmat`:
  the object owns a page-file section; `mmap` of it maps a view; `read`,
  `write`, `ftruncate` (extend) go through a kernel view of the same section.
- **NVS change needed**: page-aligned (4 KB) section offsets for views, so
  `mmap(fd, offset = 12 KB)` works. Host test first.

### 3.4 File mappings

- Phase 1 (enough for step 3): `MAP_PRIVATE` file mappings copy the file
  data into a private allocation, at the right offset, without touching the
  open file's position (fix the current bug), and work with `MAP_FIXED`.
- Phase 2: TMFS file data lives in a page-file section per inode; `read`
  and `write` use a kernel view of it; `MAP_SHARED` maps the same section
  (writes reach the file at once, as on Linux); `MAP_PRIVATE` maps it
  copy-on-write (libraries share their pages between processes).

### 3.5 Shared futexes

Key: (segment, offset in segment) for an address in a shared mapping;
(process, address) otherwise. **NVS change needed**: a small export,
`MmTmQueryMappingKey(Process, Address, &Segment, &Offset)`, that finds the
view's segment and the offset under the address-space lock (host test
first). The futex wait queues (`tmabi_linux_futex.c`) take the key as is.

## 4. Order of work (each a reviewable step with tests)

1. Mapping table + placeholder-based `mmap`/`munmap`/`mprotect`/`MAP_FIXED`
   for private memory + file `MAP_PRIVATE` by copy + `/proc/self/maps`.
   Tests: freestanding `l7_mmap.c` (partial munmap, MAP_FIXED over a
   mapping, mprotect splits, maps output) on real Linux and TimeOS.
   **Unblocks step 3** (dynamic busybox, `ld.so`).
   **Done 2026-11-13**: `l7_mmap` 55/55 on Linux 7.3 and in QEMU. NVS host
   test `VmLinuxMappingSequences` (t_vm.c) replays the sequences the module
   produces (split at any page, across a 64 KB line, holes, recommit,
   single-page protection, clone, coalesce).
2. `MAP_SHARED | MAP_ANONYMOUS` as an inherited section. Test: parent and
   forked child see each other's writes.
   **Done 2026-11-13**: a block of the mapping table may be a section view
   (referenced section object and offset). `munmap` of part of a view puts
   the whole view back to a placeholder and maps the pieces still in use
   again at their offsets (4 KB view offsets, section 7). New export
   `MmTmUnmapViewToPlaceholder` (wrapper around NVS's own unmap with
   `PreservePlaceholder`). Host test `SectionPlaceholderViewClone`
   (t_section.c): a placeholder-replacing view survives clone, both spaces
   share pages and futex key. `l7_mmap` 69/69 on Linux and in QEMU,
   including a futex between two processes. Limit: a shared mapping cannot
   be laid with `MAP_FIXED` into a private block that is still partly in
   use (`-ENOMEM`, logged).
3. NVS: page-aligned view offsets and `MmTmQueryMappingKey`, with host
   tests. Then shared futexes. Test: two processes, a futex in shared
   memory, wake across processes; glibc process-shared mutex
   (`PTHREAD_PROCESS_SHARED`).
4. `memfd_create`, `/dev/shm` + `shm_open`, SysV shm.
5. TMFS files backed by sections; `MAP_SHARED` file mappings; shared
   library pages.
   **Done in part 2026-11-13**: a TMFS inode switches from a pool buffer to
   a page-file section the first time it is mapped `MAP_SHARED`; its `Data`
   is then a system-space view of that section, so `read`, `write`,
   `ftruncate` and every user mapping use the same pages. Growth extends the
   section in place (new NVS export `MmTmExtendSection`, page-file sections
   only, over `MiSegmentExtend`; host test `SectionPageFileExtendLive`: a
   view mapped before the extend keeps working and shares pages with a
   larger one) and maps a new system view. TMFS read, write and truncate
   now hold the inode lock (the system view can be replaced) and copy
   user buffers under `__try` inside it. `msync` added. `l7_mmap` 90/90.
   Not done: `MAP_PRIVATE` file mappings as copy-on-write views (library
   pages shared between processes); files are not section-backed from
   creation.

## 5. Risks

- Placeholder splitting and coalescing are rarely exercised in NVS so far;
  step 1 must add host tests for the sequences `ld.so` produces.
- Commit charge: shared sections are charged once; private copies of
  libraries (phase 1) cost memory until phase 2.
- Everything under the address-space lock must not call into TMFS (lock
  order: TMFS first, then NVS).

## 6. Open questions for the owner

1. Placeholders in the personality (proposed), or a page-granularity flag
   in NVS for Linux processes?
2. Approve the NVS additions (4 KB view offsets, mapping key export) with
   host tests?
3. Approve the order (step 1 first, since it unblocks dynamic busybox)?

## 7. NVS additions (done 2026-11-13, host tests first)

1. **Page-aligned section offsets for a view that replaces a placeholder**
   (`MiMapViewInternal` in `nvs/section/section.c`, and the same check and
   offset rounding in `NtMapViewOfSection`, `nvs/nt/ntsection.c`). The view
   already stored its offset in pages; only the input check asked for
   64 KB. Without `MEM_REPLACE_PLACEHOLDER` the 64 KB rule is unchanged.
   This is also what Windows does (`MapViewOfFile3`), so it is not a
   TimeOS-only behaviour. Host test: `SectionPlaceholderPageOffset`.
2. **Mapping key**: `MiQueryViewKey(Space, Address, &Segment, &Offset)`
   returns the referenced segment and byte offset for an address in a
   shared (not copy-on-write) section view, `STATUS_NOT_MAPPED_VIEW` for
   private memory, placeholders, copy-on-write and image views. Kernel
   exports for the personality: `MmTmQueryMappingKey`,
   `MmTmReferenceMappingKey`, `MmTmReleaseMappingKey`. Host test:
   `SectionViewKey` (two address spaces, different bases and a page-offset
   view give the same key; reference counts balance).

Host suite: 266 of 269 pass before and after; the 3 failures are the same
thread-sanitizer runs (`mm_*_tsan.sys`, `cc_tsan.ntcopy`), where the
sanitizer cannot follow the test shim's `longjmp`.

`futex` (`tmabi_linux_futex.c`) uses the key now: without
`FUTEX_PRIVATE_FLAG`, an address in a shared mapping is keyed by (mapping,
offset), anything else by (process, address). A waiter holds a reference on
its mapping. The cross-process test needs `MAP_SHARED` memory and comes with
step 2 of section 4.
