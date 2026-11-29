# Windows programs started from Linux (PE exec)

Status: implemented 2026-11-29. The owner chose "Linux runs .exe" for how
Dinit runs NT programs (the `nt-svc@` services). Option
`ENABLE_TM_LINUX_PE_EXEC` (default ON, needs the Linux personality). Code:
`ntoskrnl/tmabi/tmabi_linux_pexec.c`, called from `tmabi_linux_exec.c`.

## Why

Dinit supervises processes: it forks, execs, waits for the exit status and
sends signals. To supervise NT programs (the NT services front end in
`dinit-init.md`) and to let Linux scripts use NT tools (`cmd.exe`,
`sc.exe`, `tm-ntsvc.exe`), a Linux `execve` of a Windows program has to
behave like an `execve` of a Linux program, as Wine's binfmt handler or
WSL's interop do on their systems. The program itself must still run as a
real NT process (NT loader, NT subsystem, its own token and handles); it is
never wrapped in an ELF or loaded into the Linux process.

## Model

- `execve` of a file whose first two bytes are `MZ` goes to
  `TmLinuxExecPe` instead of the ELF loader. The file must be on an NT
  drive (`/mnt/<letter>/...`, or `/System/NT`, which links to the system
  root's `Windows` folder); anything else (a `.exe` in the Linux root, in
  `/tmp`) is `-ENOEXEC`, as on Linux without a binfmt handler.
- The kernel creates the NT process (`ZwCreateUserProcess`) and the calling
  Linux process becomes its **stand-in**: it keeps its pid, parent, process
  group, session and controlling terminal, so the caller's `wait4`, `kill`
  and job control work unchanged. Like after any successful `execve`, the
  other threads end, caught signals go back to default and close-on-exec
  descriptors close.
- **Command line.** `argv[0]` is replaced by the program's DOS path in
  quotes (cmd.exe parses its own command line and needs a real path);
  `argv[1..]` are converted from UTF-8 and quoted with the Microsoft C
  runtime rules (spaces, tabs, quotes and the backslashes before them).
  Longer than 32766 characters: `-E2BIG`.
- **Environment.** A minimal NT one: `SystemRoot`, `windir`,
  `SystemDrive`, `Path` (System32 and the system root), `ComSpec`. The
  Linux environment is not passed (its `PATH`, `HOME` mean other things);
  the working directory is `System32`.
- **Standard handles.** Standard input is `\Device\Null`; standard output
  and error are two named pipes (`\Device\NamedPipe\TmPeExec.<n>`) that
  the stand-in copies to its own descriptors 1 and 2 (so to a Linux pipe,
  a file, a terminal or Dinit's log), polling every 10 ms.
- **No console.** `ConsoleHandle` is -4, Wine's "started from a Unix shell
  without a terminal" (`CONSOLE_HANDLE_SHELL_NO_WINDOW`): the program has no
  console, console calls fail with `ERROR_INVALID_ACCESS`, and console
  programs it starts (both ends of `cmd /c a | b`) inherit the value instead
  of each creating a console, so they keep the pipe handles. Values tried
  and rejected (2026-11-29): -1, which in TimeOS's Wine-derived console code
  means "create a new console" (not "detached" as in NT); NULL (detached),
  which makes every console child of `cmd.exe` create a console of its own,
  replacing the pipe handles, so pipelines hang; -2 (a hidden `conhost`),
  which fails early in boot when the processes Dinit starts cannot create
  the non-interactive window station (access denied, 0xc0000142 dialogs).
- **Exit.** When the NT process has ended and both pipes are drained, the
  stand-in exits with the low 8 bits of the NT exit code, so `cmd /c exit 3`
  gives status 3 to the Linux parent.
- **Signals.** A signal that would end the stand-in (SIGTERM from `kill`
  or Dinit's stop, SIGINT from the terminal, SIGKILL) terminates the NT
  process with `STATUS_CONTROL_C_EXIT` first.

The other direction, an NT process starting a Linux program
(`ps/process.c`): the NT parent's standard handles are passed when they are
pipes, files or `\Device\Null` (consoles are not; a Linux program writing to
an NT console needs the NT console front end, not done). They appear in the
Linux process as descriptors 0-2 (`TM_SPECIAL_NTFILE`, reads and writes go
through `ZwReadFile`/`ZwWriteFile`), so `cmd /c echo x | busybox tr ...`
works.

## Not yet

- Windows GUI programs started from Linux have no window station or
  desktop of their own choosing; they get whatever the default connection
  gives them. Starting them from a Linux terminal for the NT desktop is
  untested.
- Standard input is always `\Device\Null`: interactive NT console programs
  run from a Linux terminal cannot be typed into.
- No binfmt-style registration (`/proc/sys/fs/binfmt_misc`); the `MZ` check
  is built in.
- The NT process is not in the Linux process's job or jail.

## Tests

- `tests/alpine/nt-services.sh` (`tests/alpine/run.sh --script nt-services.sh
  --uefi`): `cmd /c echo`, exit codes, standard error, SIGTERM ending the NT
  process, `-ENOEXEC` outside an NT drive, `tm-ntsvc.exe`, the `nt-svc@`
  services under Dinit, pipes in both directions.
- `tests/alpine/nt-pipe.sh`: NT handles as a Linux program's descriptors.
