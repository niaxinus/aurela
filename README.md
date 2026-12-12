# Aurela

Aurela is a statically typed, natively compiled programming language with indentation-based syntax,
type inference and a module-oriented design (modules instead of classes). The compiler (version
**4.0.0**) is written in C++23 and emits LLVM IR, which is turned into a native binary by
`nxcc` (if installed) or plain `clang`.

```
module main
use io

fn fib(n: int) -> int
    if n < 2
        return n
    return fib(n - 1) + fib(n - 2)

fn main()
    n := 10
    io.print(fib(n))
```

> Language keywords are English (`fn`, `record`, `enum`, `match`, ...), while the standard library
> module names, error messages and most documentation are Hungarian (`rendszer`, `halo`, `bajtok`, ...).

## Features

- Indentation-based blocks, no colons; static types with inference (`x := 1`)
- Records, enums with exhaustive `match`, tuples, generics with constraints, string interpolation (`$"..{x}.."`)
- Automatic reference counting with copy-on-write value semantics
- Error handling with `T!`, `try` and `else`
- `async fn` / `await` / `Task[T]` on a multi-threaded scheduler, channels, plus a C++-style `async(f, ...)` with `get()` / `wait()`
- Atoms (`:ok`), tuple patterns and `when` guards, `cond` and the `|>` pipe, borrowed from Elixir
- Bash-style output redirection for a single statement: `expr > "file"`, `>>`, `<`, `2>`
- Parallel list operations: `par_map`, `par_filter`, `par_reduce`
- One language for several targets: native code, GPU kernels (`gpu.map`, via SPIR-V and OpenCL) and
  Linux kernel BPF programs (`@bpf("xdp")`, tracepoints, LSM, sched_ext)
- Fixed-width integers (`u8` ... `u64`, `i8` ... `i32`, `f32`) with checked overflow, `packed record`
- C interop through `unsafe module` and `extern`
- Built-in test blocks (`test "name"`), formatter, doc generator, REPL, language server

## Requirements

- A C++23 compiler (`g++`) and `make`-free shell build (`build.sh`)
- `clang` / LLVM (tested with 22.1), with a SPIR-V backend for GPU code and `ld.lld` for ThinLTO
- Optional: `nxcc` (used automatically when on `PATH`), an OpenCL 2.1+ driver with SPIR-V support
  (e.g. Mesa rusticl) for the GPU, `musl-clang` / `musl-gcc` for `--statikus` builds, `bpftool` for BPF work
- Linux x86-64

## Build

```sh
./build.sh          # produces build/aurela
./test.sh           # full test suite (long)
```

Run a single area while developing, for example the language feature tests:

```sh
build/aurela teszt tests/jellemzok
```

## Usage

```sh
aurela                          # interactive mode (REPL)
aurela run examples/fib.aur     # compile and run
aurela build main.aur -o prog   # native binary
aurela build main.aur --profil size --hordozhato --vedett
aurela ir main.aur              # print the generated LLVM IR
aurela teszt tests/jellemzok    # run the test blocks of a file or directory
aurela mer examples             # benchmark; --cpp compares against C++
aurela fmt --ellenoriz src      # check formatting
aurela uj myproject             # new project skeleton
aurela doksi                    # language reference (pager)
aurela bevezeto                 # beginner tutorial
aurela lsp                      # language server (stdio)
```

Build profiles (`--profil`): `safe` (`-O2`), `max` (default, `-O3`, tuned to the host CPU, ThinLTO),
`fast` (`max` + `-ffast-math`), `size` (`-Oz`), `debug` (`-O0`, ASan + UBSan). Other flags:
`--hordozhato` (generic x86-64 instead of the host CPU), `--vedett` (anti-reverse-engineering
hardening), `--statikus` (static musl binary).

## Documentation

- [`docs/bevezeto.md`](docs/bevezeto.md): tutorial, from zero to a tested multi-module program in about an hour
- [`docs/nyelv.md`](docs/nyelv.md): the language reference (also embedded in the compiler: `aurela doksi`)
- [`docs/tanulmany.html`](docs/tanulmany.html): why Linux + BPF rather than a custom kernel
- [`examples/`](examples): small programs for each feature (`fib`, `adatok`, `async`, `gpu`, `elixir`, `parhuzamos`, `zlib`, ...)

## Repository layout

| path | contents |
|---|---|
| `src/fordito/` | the compiler: lexer, parser, type checker, code generator, GPU and BPF back ends, driver, formatter, REPL, LSP |
| `src/runtime/` | the C runtime linked into programs (ARC and containers, scheduler, I/O, GPU, BPF loader) |
| `tests/` | feature tests (`jellemzok`), error-message tests (`hibak`), C++ unit tests (`egyseg`) |
| `tools/` | benchmarks (`meres`), regression programs, editor syntax files (Kate, Sublime Text, vim, micro), reference compiler |
| `archive/3.5.0-rust/` | the previous Rust implementation (3.5.0), kept as the port's reference |

## Status

The C++ 4.0.0 compiler is a port of the Rust 3.5.0 / 3.6.0 compiler. Its output is checked byte for byte
against the reference on hundreds of programs (`tools/ir_osszevet.py`), and the language feature suite
passes on one and on many threads. See `CLAUDE.md` for the detailed project notes (in Hungarian).

## License

No license has been chosen yet.
