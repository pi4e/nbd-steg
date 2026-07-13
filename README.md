# nbd-steg: Hiding volumes inside regular files

## Overview

nbd-steg is a steganographic [nbdkit](https://gitlab.com/nbdkit/nbdkit) plugin written in C that lets you disguise a block device as one or more innocuous files on Linux, with minimal overhead.

It is aimed at low-sophistication adversaries (e.g. casual border inspections) where the goal is plausible deniability rather than strong security. The on-disk format is straightforward to detect, so it is **not** suitable against a capable forensic examiner.

## How it works

nbd-steg exposes a single virtual block device backed by one or more "carrier" files. Reads and writes are translated into the appropriate carrier at the appropriate offset, so the fragments appear to the application as one contiguous volume.

Two carrier types are supported:

- **`.gguf`** — data is embedded steganographically inside a structurally valid GGUF file disguised as a tiny Qwen3 model (`n_embd=2`, `n_head=1`, `n_layer=1`, `n_vocab=2`). The hidden region is carved out of oversized FFN tensors. On first use nbd-steg creates the carrier and records the hidden region; on later runs it parses the file to recover the stored offset and size. This is the stealthier option.
- **Raw files** (any other extension, or none) — the file is simply truncated to the declared `size` and used directly. No steganography is performed; the carrier is obviously the wrong size.

Multiple carriers can be chained; they are concatenated in the order given.

## Building from source

You will need:

- `cmake` ≥ 3.10
- a C11 compiler
- `pkg-config`
- `nbdkit` **and** its development headers (`nbdkit-devel` on Fedora/RHEL, `nbdkit-dev` on Debian/Ubuntu)

On the client side you will additionally need `nbd-client` and the `nbd` kernel module.

Then:

```shell
cmake -B build
cmake --build build -j$(nproc)
```

This produces `build/nbd-steg.so`, which you pass to `nbdkit` (see [Usage](#usage)).

## Usage

After building the shared object, start the server with `nbdkit`:

```shell
nbdkit -U /tmp/very_secret_socket.sock ./build/nbd-steg.so size=100M file=/tmp/one.gguf size=100M file=/tmp/two.gguf
```

Then attach a client (requires root, and `/dev/nbd0` must be free):

```shell
nbd-client -u /tmp/very_secret_socket.sock /dev/nbd0
```

The example above creates two carrier files, `one.gguf` and `two.gguf`, 100 MB each. nbd-steg handles addressing so that the fragments appear as a single contiguous volume to the application.

It is recommended to layer LUKS on top of the resulting block device, because nbd-steg does not currently implement encryption.

### Configuration reference

The plugin accepts the following keys, which may be repeated to chain carriers:

| Key | Description |
|-----|-------------|
| `size=` | Size of the **next** carrier (e.g. `100M`). Must precede each `file=`. |
| `file=` | Path to a carrier file. A `.gguf` extension embeds data steganographically; any other extension (or none) is treated as a raw carrier. |

`size=` must always be specified before its corresponding `file=`; otherwise the plugin reports an error.

## LLM usage

LLMs were used to generate `steg_gguf.h`, `scramble.py`, and parts of `main.c`. Every site that used an LLM is marked with the `VIBECODED` C macro. The macro serves two roles: it token-glues the `#include`s of generated headers (`#include VIBECODED "steg_gguf.h"`) and prefixes the generated `fastfetch_plugin_setup()` function. To remove all AI-generated code, delete the `#define VIBECODED` line in `main.c` and follow the resulting compiler errors (or `grep VIBECODED`) to review each site.

## Camouflage

The compiled shared object should be hidden or renamed using common sense — once `nbdkit` is running it is difficult to disguise the server process. To reduce the attack surface, also hide any scripts used to launch it.

`fastfetch_plugin_setup()` is provided for this purpose (you may want to rename it). It is an exported symbol that builds the `nbdkit` argv from scrambled in-binary data, forks `nbdkit`, waits for the socket to appear, and then runs `nbd-client` to attach the device to `/dev/nbdN`. A host program can load it like so:

```c
/* rename the .so and dlopen it from an innocuous-looking binary */
void *h = dlopen("./libfastplugin.so.1", RTLD_NOW);
int (*setup)(void) = dlsym(h, "fastfetch_plugin_setup");
setup();
```

The NBD minor number defaults to `0` and can be overridden with the `PLUGIN_MAX_MODELS` environment variable (0–15).

## Limitations

- **No encryption.** Use LUKS or equivalent on top of the block device.
- **Detectable carriers.** A raw carrier is obviously oversized; even `.gguf` carriers may exhibit anomalies under scrutiny.
- **Detectable server.** While `nbdkit` is running it is visible in the process table and via the Unix socket it listens on.
- **No integrity protection.** Corruption of a carrier can destroy the hidden volume.

## License

The Unlicense
