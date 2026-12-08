# Speed and memory against Swift

Measured on 8 December 2026 at commit cb7380a, on an Apple silicon Mac. Before each input, the run waited for a 1-minute load average under 5; the reader runs started at 2.3 to 4.9, median 3.6. Inputs were the app's test scenes and a synthetic maximum object: 4,096 dense chunks of 32,768 voxels, 268 MB decoded. Swift is this package's `vmax-object`. The C, Rust and Python columns are the portable readers and writers in this repository, built with `-O2`, `--release` and Python 3.9 respectively.

## Reading

Each reader decodes every snapshot and walks every voxel into a checksum, which is the `read` mode of each command-line reader. Each figure is the median wall time of 5 runs after one warm-up. Rows over several files give the sum, one process per file. For scenes, Swift reads only the voxel contents files a scene names; the other readers read the whole scene, including scene.json, palettes and animation.

| Input | Decoded MB | Swift | Python | C | Rust |
| --- | --- | --- | --- | --- | --- |
| 39 scenes | 201 | 711 ms | 16,501 ms (23.2×) | 331 ms (0.47×) | 343 ms (0.48×) |
| Largest scene | 120 | 264 ms | 4,451 ms (16.9×) | 134 ms (0.51×) | 168 ms (0.64×) |
| 324 contents files, compact | 460 | 1,969 ms | 63,369 ms (32.2×) | 1,091 ms (0.55×) | 1,131 ms (0.57×) |
| The same, original encoding | 460 | 2,879 ms | 65,215 ms (22.7×) | 1,292 ms (0.45×) | 1,314 ms (0.46×) |
| 32 history files, compact | 88 | 207 ms | 7,543 ms (36.5×) | 122 ms (0.59×) | 124 ms (0.60×) |
| The same, original encoding | 88 | 377 ms | 7,334 ms (19.4×) | 150 ms (0.40×) | 149 ms (0.40×) |
| Synthetic maximum object, compact | 268 | 346 ms | 14,724 ms (42.5×) | 229 ms (0.66×) | 185 ms (0.53×) |

CPU time (user plus system) from the same runs gives the same ordering. C and Rust read 1.5 to 2.5 times as fast as Swift, and Python 17 to 43 times slower.

Peak resident memory, the largest of the row's files, in MiB:

| Input | Swift | Python | C | Rust |
| --- | --- | --- | --- | --- |
| 39 scenes | 149 | 128 | 95 | 87 |
| Largest scene | 178 | 176 | 167 | 142 |
| Contents, compact | 46 | 92 | 40 | 42 |
| Contents, original encoding | 112 | 82 | 44 | 44 |
| History, compact | 27 | 58 | 21 | 22 |
| History, original encoding | 63 | 60 | 22 | 23 |
| Synthetic maximum object | 337 | 493 | 325 | 329 |

To repeat the reading measurements, build `vmax-object` with `swift build -c release --product vmax-object` and the C and Rust readers as [Reading and writing objects](languages.md) shows, then run:

```sh
python3 -I interop/bench.py --swift .build/release/vmax-object --app DIR --max-load 5 \
  "Python=python3 -I portable/python/vmax.py read" "C=./vmax_summary read" \
  "Rust=portable/rust/target/release/examples/vmax_summary read"
```

## Writing

Each converter reads a file and writes it in the target encoding. Every figure is the median CPU time (user plus system) and the largest peak resident memory of the converting process. The converters take turns: one warm-up round, then 5 rounds in which each converter runs once, so all of them meet the same machine. A converter whose warm-up takes over a minute runs only that once; this was Python on the three rows marked (1 run). Before each run, the 1-minute load average was 3.0 to 5.0, median 4.3.

| Input | To | Swift | Python | C | Rust |
| --- | --- | --- | --- | --- | --- |
| Largest app object, original | compact | 0.12 s / 120 MiB | 36.6 s / 132 MiB | 0.11 s / 54 MiB | 0.10 s / 52 MiB |
| Largest app object, original | original | 0.55 s / 196 MiB | 85.8 s / 171 MiB (1 run) | 0.32 s / 123 MiB | 0.27 s / 87 MiB |
| Largest app object, original | plist | 0.56 s / 228 MiB | 37.1 s / 203 MiB | 0.15 s / 116 MiB | 0.04 s / 78 MiB |
| Largest app object, compact | original | 0.43 s / 93 MiB | 46.8 s / 171 MiB | 0.20 s / 81 MiB | 0.26 s / 84 MiB |
| Largest app history, original | compact | 0.06 s / 65 MiB | 5.2 s / 81 MiB | 0.03 s / 24 MiB | 0.04 s / 24 MiB |
| Largest app history, original | original | 0.24 s / 105 MiB | 17.3 s / 101 MiB | 0.08 s / 60 MiB | 0.08 s / 43 MiB |
| Synthetic maximum object, original | compact | 0.91 s / 938 MiB | 381 s / 714 MiB (1 run) | 0.90 s / 431 MiB | 1.11 s / 426 MiB |
| Synthetic maximum object, compact | original | 2.37 s / 699 MiB | 562 s / 1,041 MiB (1 run) | 1.98 s / 674 MiB | 2.35 s / 686 MiB |

C and Rust write with less memory than Swift, and as fast or faster, except Rust converting the synthetic maximum object to compact, which takes 1.2 times Swift's time. Python writes the same bytes, but its LZFSE and LZ4 encoders are pure Python, so it is 65 to 420 times slower than Swift. For bulk conversion, use C or Rust.

To repeat the writing measurements, build `vmax-object` as above, the C converter from portable/c/vmax_convert.c and the Rust one with `cargo build --release --bin vmax_convert` in portable/rust, then run:

```sh
python3 -I interop/bench_writers.py --swift .build/release/vmax-object --app DIR \
  "Python=python3 -I portable/python/vmax.py" "C=./vmax_convert" \
  "Rust=portable/rust/target/release/vmax_convert"
```
