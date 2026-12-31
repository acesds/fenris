# Fenris

Fenris is an x64 PE executable packer: `fenris pack input.exe output.exe` gives you a self-contained `output.exe` that unpacks the original straight into memory and runs it. No temp file, no `CreateProcess`, no second process.

It’s made mainly for 64k intros, so the model is tuned towards GLSL source and x64 machine code. The general design follows the excellent [squishy](https://logicoma.io/squishy/), or at least what I could grasp from the slides about it. I needed something more tunable for my use case, though, so I decided to build my own.

The result has a fairly fat stub (6,144 bytes), but that paid off in my case: it managed to beat squishy by just the tiny margin I needed. That overhead can hurt for other use cases, though. So, if you need a good battle-tested packer for your releases, go use squishy.

I’m still releasing Fenris because someone might find something useful in it.

You *can* use Fenris as a general-purpose packer, but outside its sweet spot the ratio is only around the PPM level, and it’s pretty slow. Also, don’t expect great results on a real, full-featured Windows binary (see [Known limitations](#known-limitations)).

## How it works (the short version)

- The packed exe is a tiny stub plus one compressed stream holding the whole input file.
- The compressor is a PAQ-ish context-mixing model: lots of contexts predict the next bit, a small neural-ish mixer blends the predictions, and a range coder turns the result into bytes. Some contexts only switch on for source text, others only for x64 code.
- Code sections go through a reversible branch/RIP-target filter before compression, which makes calls and jumps much easier to predict.
- The stub itself is squeezed too: a very small first stage unpacks the real decoder (stage 2) with simple LZ decoder, and stage 2 then decodes the payload. That way the big model code is paid for at compressed rates.

## Command line

```
fenris compress|-c <in> <out> [--quiet]
fenris decompress|-d <in> <out> [--quiet]
fenris test|-t <in> [--quiet]
fenris dump <in> [--quiet]
fenris stub-overhead
fenris pack|-p <in.exe> <out.exe> [--quiet] [--reloc | --no-reloc]
fenris unpack|-u <packed.exe> <out.exe> [--quiet]
```

- `pack` / `unpack`: pack an exe, or recover the original from a packed one.
- `compress` / `decompress`: the raw compressor on any file, no exe wrapping.
- `test`: compress, decompress, and compare, to check the round trip.
- `dump`: show a compressed file's size breakdown and ratio.
- `stub-overhead`: report the fixed cost of the stub as actually shipped.
- `--quiet`: hide the progress indicator (the result line still prints).

`pack` automatically uses the smaller address-preserving (no-reloc) stub when the input is eligible (no exports, no TLS). The catch is that those packed exes lose ASLR. `--reloc` forces the general, ASLR-friendly stub, and `--no-reloc` forces the no-reloc one (it errors out if the input isn't eligible). Resources don't affect this choice either way.

## Resources (icons, version info, manifests, ...)

The stub never registers the unpacked payload with the OS loader as the process's own module, so anything that resolves "my own module" (`GetModuleHandle(NULL)`, `FindResource`, `LoadIcon`, the OS loader's own manifest processing, ...) would otherwise find the *stub's* module, not the payload's.

`fenris pack` handles this by carrying the input's `.rsrc` section, if it has one, **uncompressed**, as a genuine extra section on the packed exe itself — the actual file Windows loads. Since every "find my own module" lookup resolves to that file anyway, the resources just work, with no loader tricks needed. You'll see a one-line warning when this happens:

```
fenris: 'foo.exe' has 2112 bytes of resources (icons/version info/manifest/...) -- carried uncompressed, not compressed
```

The cost is exactly what it sounds like: those bytes ship uncompressed (plus the usual section-alignment rounding), because the manifest in particular has to be valid before any of fenris's own code ever runs. For the icon-and-manifest-sized resource sections typical of small tools this is a modest, fixed add-on; for a resource-heavy GUI application (many dialogs, bitmaps, multiple icon sizes) it can be a more noticeable chunk of the packed size. For fenris's actual target — 64k intros — this almost never matters, since those payloads essentially never carry resources at all; this exists so packing one that happens to carry a small icon doesn't need a special case.

## Known limitations

- **Not for packing real, off-the-shelf Windows executables.** `fenris pack` doesn't refuse these, but it isn't built for them either: `src/stub/peLoader.h` is a small, from-scratch PE loader, and real system binaries exercise things it's never been tested against. A spot check against the system admin tools in Windows itself (`logman.exe`, `cmd.exe`, `perfmon.exe`, and others) packed fine but **about two-thirds of them crashed or hung on launch**, for reasons not yet root-caused. The other third ran correctly. If you need to pack a real third-party or OS-shipped `.exe`, don't — use something built for it (squishy, UPX, ...). Fenris is for executables you built yourself, kept small and simple, like a 64k intro.
- **Antivirus false positives.** Packed executables often get flagged by antivirus software, simply because malware uses packers too. That can hit both fenris itself and anything you pack with it, and Windows SmartScreen may warn about the unsigned download.
- **Memory hungry.** The model needs several hundred MB of zeroed scratch memory at run time.
- **Windows only.** x64, MSVC or clang-cl. No portability plans for now.
- **No automated tests.** The round trip (`fenris test`, or pack, run, unpack, and byte-compare) is how I check correctness.

## Build

You'll need (Windows x64 only):

- Visual Studio 2022 with the "Desktop development with C++" workload (MSVC, plus `ml64.exe` for the assembly LZ decoder).
- CMake 3.23 or newer.
- For the default `clang` preset, the **standalone LLVM package** from [releases.llvm.org](https://releases.llvm.org), installed to `C:\Program Files\LLVM`. The clang bundled with Visual Studio still builds, but gives you a noticeably bigger stub.

Then:

```
build.bat
```

or by hand:

```
cmake --preset clang -S .
cmake --build build --config Release
```

That produces `fenris.exe`, `fenris-stub.exe`, and `fenris-stub-noreloc.exe` in `build\bin\Release\`. Keep all three in the same folder: `fenris.exe` finds the stub templates next to itself and grafts a patched copy onto every packed exe. You never run the stub files directly. To make a release zip, run `package.bat`: it builds, then writes `dist\fenris-<version>-win-x64.zip` and its SHA-256 checksum.

No standalone LLVM? There's an MSVC fallback (the general stub comes out about 512 bytes bigger):

```
cmake --preset msvc -S .
cmake --build build-msvc --config Release
```

Try it out:

```
build\bin\Release\fenris.exe pack myprogram.exe myprogram.packed.exe
build\bin\Release\fenris.exe unpack myprogram.packed.exe myprogram.unpacked.exe
```

## Where things live

- `src/engine/`: the context-mixing model, compiled into both `fenris.exe` and the stubs.
- `src/format/`: the container header and hunk table layout.
- `src/filter/`: the x64 instruction parser and the reversible branch filter.
- `src/lz/`: the small LZ codec used to compress stage 2 of the stub (including the hand-written asm decoder).
- `src/pack/`: the `fenris.exe` command line, the encoder, and the PE rewriting.
- `src/stub/`: the runtime that ships inside every packed exe — the two-stage bootstrap, the in-process PE loader, import resolution.
