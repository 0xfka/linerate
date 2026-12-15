# AGENTS.md

linerate reads pcapng files from NVMe with io_uring and will send the packets through a NIC at the highest packet rate the hardware allows. The TX backend doesn't exist yet. Input restrictions are in [docs/assumptions.md](docs/assumptions.md), the design is in [docs/design.md](docs/design.md).

## What agents work on

| Area                                                                       | Allowed                     |
| -------------------------------------------------------------------------- | --------------------------- |
| Core engine: `src/`                                                        | Code review only            |
| Tools: `tools/`, `scripts/`                                                | Write and change when asked |
| CI/CD: `.github/`, `ci/`                                                   | Write and change when asked |
| Build: CMake and other build files                                         | Write and change when asked |
| Formatting, linting, hooks: clang-format, clang-tidy, clangd, `.githooks/` | Write and change when asked |
| Tests: `tests/`                                                            | Write and change when asked |
| Fuzzing, including its mocks                                               | Write and change when asked |
| Documentation                                                              | Write only when asked       |
| Anything else                                                              | Ask first                   |

Do only what was asked. A refactor keeps behavior exactly the same.

Some tools include headers from `src/`. Changing those headers is a core engine change.

Fuzzing scenarios aim at a specific bug in the block state machine, such as reads completing out of order or a packet ending exactly on a block boundary. Don't write blind fuzzers that only feed random input.

The code documents what it does, so don't write documents that explain it. Documentation covers building and benchmarking.

## Build

Use a Debug build for everything except benchmarks. Always pass the build type, because CMake falls back to Release without it.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
```

- Needs clang, mold, CMake, Ninja, pkg-config and the liburing headers. Debug also needs compiler-rt for the sanitizers. On Fedora: `clang compiler-rt mold cmake ninja-build pkgconf-pkg-config liburing-devel`. The first configure downloads GoogleTest.
- Debug enables ASan, UBSan and `assert`. It uses a 2 MiB buffer and no IOPOLL.
- Release defines `NDEBUG`, which removes every `assert`. It uses a 1 GiB buffer and IOPOLL. `LN_CHECK` stays active in both.
- The io_uring tests are skipped unless `LINERATE_URING_FILE` points to a file of at least 2 MiB in Debug, or 1 GiB in Release, on a filesystem that supports `O_DIRECT`. ctest still lists the `uring` entry as passed when they are skipped, so check the `uring_test.*` entries and report skipped tests as skipped.

`build/pcapng_gen --size <GiB>` writes a test capture into the current directory.

### Running

Building needs no hugepages, but running does. Minimum free pages:

| Program                  | 2 MiB | 1 GiB |
| ------------------------ | ----- | ----- |
| Debug `binary` and tests | 2     | 0     |
| Release `binary`         | 1     | 1     |
| `pcapng_gen`             | 0     | 0     |

Release `binary` registers a 1 GiB io_uring buffer and `pcapng_gen` an 18 MiB one. A non-root user needs a high enough locked memory limit: `ulimit -l` should print `unlimited` or more than the buffer size.

### IOPOLL support

Release reads the pcapng file with IOPOLL, so the file passed to `build/binary` must be on a filesystem that supports it. Otherwise the first read fails with `EOPNOTSUPP` and the program aborts. Where the binary itself is stored doesn't matter. Release `pcapng_gen` also uses IOPOLL, so its output directory has the same requirement.

To check a filesystem:

1. Get the filesystem type with `findmnt -no FSTYPE -T <file>` and the kernel version with `uname -r`. Use only the first two numbers of the version: `7.3.8-300.fc45.x86_64` becomes `v7.3`.
2. Open `https://elixir.bootlin.com/linux/<version>/source/fs/<fsname>/file.c`. Some filesystems name it `<fsname>_file.c`, such as `fs/xfs/xfs_file.c`.
3. Find `const struct file_operations <fsname>_file_operations` and look for this line (the spacing can differ):

```c
.iopoll = iocb_bio_iopoll,
```

If the line is missing, the filesystem isn't supported. In Linux 7.3, ext4 and XFS have it and Btrfs doesn't.

The NVMe driver also needs poll queues, which are off by default: boot with `nvme.poll_queues=1` or more.

## Code review

Report what you find and don't fix it, unless you were told to. For each finding, give the file and line, the input or state that triggers it, and what goes wrong.

Focus on:

- Off-by-one errors: `<` or `<=`, the first and last block, data ending exactly on a boundary.
- Counters and indexes incremented, decremented or subtracted twice, or missed on one branch.
- An index used before or after its increment when the other was meant.
- Wraparound: missing or wrong masks, and reads that cross into the second mapping.
- Integer width and sign: narrowing, overflow, `-1` stored in an unsigned type.
- Operator precedence in expressions that mix masks, shifts and arithmetic.
- Runtime errors checked only by `assert`, which Release removes.
- Block state changes that are out of order or skipped.
- Return values and `errno` handling of system calls and liburing. Check the man page before claiming how they behave.

Aborting on malformed input is intended, so missing recovery is not a finding. Formatting is handled by clang-format.

## Why C++

C++ is used for what it gives the engine at no runtime cost:

- Work moved to compile time: `constexpr` sizes and offsets, and layouts checked with `static_assert`.
- Memory safety without overhead: RAII for mappings, file descriptors and rings, deleted copies and moves, `std::span`.
- Types and templates instead of macros and `void*`, such as buffers parameterized by page size.
- Defined ways to read raw bytes as structs, such as `std::start_lifetime_as`.
- Direct use of kernel and C interfaces, and control over inlining and code layout.

Exceptions and RTTI are disabled in `binary` and `pcapng_gen`, but not in the tests. Prefer constructs that generate better code or catch more mistakes at compile time.

## Benchmarking

Performance numbers come only from Release builds on bare metal. Don't report numbers from virtual machines or Debug builds. Build on the machine being measured, since Release uses `-march=native`.

Kernel command line, where `x` depends on the machine:

```text
nvme.poll_queues=x hugepagesz=1G hugepages=x hugepagesz=2M hugepages=x processor.max_cstate=x isolcpus=managed_irq,domain,x nohz_full=x rcu_nocbs=x transparent_hugepage=never
```

- `nvme.poll_queues` must be at least 1, because Release uses IOPOLL.
- Reserve both hugepage sizes. The minimum counts are under [Running](#running).
- `isolcpus`, `nohz_full` and `rcu_nocbs` take the same CPU list.
- The list holds every CPU the engine uses **and its sibling hardware thread**. Nothing runs on the sibling: it shares the physical core, so any work there disturbs the measurement.
- CPU numbering differs between machines. Read the siblings instead of guessing: `cat /sys/devices/system/cpu/cpu<N>/topology/thread_siblings_list`.
- The io_uring SQ polling thread is pinned to the CPU set as `sq_thread_cpu` in `src/uring.hpp`. Include that CPU and its sibling.
- Leave CPU 0 to the system. On x86 the kernel removes the boot CPU from `nohz_full`.
- `processor.max_cstate` only affects the `acpi_idle` driver. If `/sys/devices/system/cpu/cpuidle/current_driver` says `intel_idle`, also set `intel_idle.max_cstate=x`.

After rebooting, check `/proc/cmdline` and the free hugepages before measuring. Report the CPU model, kernel version and command line with the results.

## Cloud automation

For example, renting a bare metal machine for a benchmark.

- Use spot instances.
- Use tools that work with any provider, such as OpenTofu, cloud-init, SSH and shell scripts.
- Start with the simplest setup that does the job. If another service would make it faster, cheaper or more reliable, suggest it and let the user decide. Don't add it before they agree. Show the comparison, and say which numbers are measured and which are estimates:

  | Setup             | Time per run | Cents per run |
  | ----------------- | ------------ | ------------- |
  | Without service X | x            | x             |
  | With service X    | x            | x             |

  Nothing should keep billing between runs, such as leftover disks, snapshots or reserved IPs.

- The machine MUST be terminated in every scenario: success, failure, cancellation, timeout, lost connection and spot interruption.
- Termination MUST be double-checked. After requesting it, ask the provider for the machine's state until it's reported as terminated, and fail loudly if it isn't. Also set a shutdown timer on the machine itself, in case the automation dies first.
