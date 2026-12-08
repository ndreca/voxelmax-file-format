# Speed and memory against Swift

Measured on 8 December 2026 at commit e8ac092, on an Apple silicon Mac. Before each input, the run waited for a 1-minute load average under 5; the reader runs started at 2.9 to 4.9, median 4.3. Inputs were the app's test scenes and a synthetic maximum object: 4,096 dense chunks of 32,768 voxels, 268 MB decoded. Swift is this package's `vmax-object`. The C, Rust and Python columns are the portable readers and writers in this repository, built with `-O2`, `--release` and Python 3.9 respectively.

## Reading

Each reader decodes every snapshot and walks every voxel into a checksum, which is the `read` mode of each command-line reader. Each figure is the median wall time of 5 runs after one warm-up. Rows over several files give the sum, one process per file. For scenes, Swift reads only the voxel contents files a scene names; the other readers read the whole scene, including scene.json, palettes and animation.

| Input | Decoded MB | Swift | Python | C | Rust |
| --- | --- | --- | --- | --- | --- |
| 39 scenes | 201 | 657 ms | 15,610 ms (23.8×) | 292 ms (0.44×) | 298 ms (0.45×) |
| Largest scene | 120 | 241 ms | 4,178 ms (17.3×) | 109 ms (0.45×) | 93 ms (0.38×) |
| 324 contents files, compact | 460 | 2,273 ms | 66,839 ms (29.4×) | 1,217 ms (0.54×) | 1,284 ms (0.56×) |
| The same, original encoding | 460 | 2,986 ms | 66,269 ms (22.2×) | 1,322 ms (0.44×) | 1,369 ms (0.46×) |
| 32 history files, compact | 88 | 235 ms | 7,948 ms (33.8×) | 136 ms (0.58×) | 139 ms (0.59×) |
| The same, original encoding | 88 | 379 ms | 7,323 ms (19.3×) | 151 ms (0.40×) | 147 ms (0.39×) |
| Synthetic maximum object, compact | 268 | 374 ms | 9,508 ms (25.5×) | 234 ms (0.63×) | 196 ms (0.52×) |

CPU time (user plus system) from the same runs gives the same ordering. C and Rust read 1.6 to 2.6 times as fast as Swift, and Python 17 to 34 times slower.

Peak resident memory, the largest of the row's files, in MiB:

| Input | Swift | Python | C | Rust |
| --- | --- | --- | --- | --- |
| 39 scenes | 146 | 125 | 109 | 85 |
| Largest scene | 176 | 176 | 188 | 140 |
| Contents, compact | 46 | 92 | 40 | 42 |
| Contents, original encoding | 112 | 81 | 49 | 44 |
| History, compact | 27 | 58 | 21 | 22 |
| History, original encoding | 63 | 60 | 26 | 23 |
| Synthetic maximum object | 336 | 493 | 325 | 329 |

To repeat the reading measurements, build `vmax-object` with `swift build -c release --product vmax-object` and the C and Rust readers as [Reading and writing objects](languages.md) shows, then run:

```sh
python3 -I interop/bench.py --swift .build/release/vmax-object --app DIR --max-load 5 \
  "Python=python3 -I portable/python/vmax.py read" "C=./vmax_summary read" \
  "Rust=portable/rust/target/release/examples/vmax_summary read"
```

## Writing

Each converter reads a file and writes it in the target encoding. Every figure is the median CPU time (user plus system) and the largest peak resident memory of the converting process. Runs: 5 after one warm-up, 3 for Python, and 1 for Python on the maximum object.

| Input | To | Swift | Python | C | Rust |
| --- | --- | --- | --- | --- | --- |
| Largest app object, original | compact | 0.11 s / 119 MiB | 34.4 s / 129 MiB | 0.11 s / 64 MiB | 0.11 s / 52 MiB |
| Largest app object, original | original | 0.55 s / 197 MiB | 81.0 s / 184 MiB | 0.31 s / 125 MiB | 0.27 s / 85 MiB |
| Largest app object, original | plist | 0.57 s / 230 MiB | 35.7 s / 206 MiB | 0.14 s / 114 MiB | 0.04 s / 78 MiB |
| Largest app object, compact | original | 0.43 s / 93 MiB | 46.8 s / 163 MiB | 0.20 s / 88 MiB | 0.26 s / 84 MiB |
| Largest app history, original | compact | 0.05 s / 65 MiB | 5.1 s / 80 MiB | 0.03 s / 29 MiB | 0.04 s / 24 MiB |
| Largest app history, original | original | 0.24 s / 105 MiB | 17.2 s / 101 MiB | 0.08 s / 60 MiB | 0.08 s / 43 MiB |
| Synthetic maximum object, original | compact | 0.92 s / 938 MiB | 357 s / 715 MiB | 0.91 s / 545 MiB | 1.14 s / 428 MiB |
| Synthetic maximum object, compact | original | 2.39 s / 699 MiB | 668 s / 1,066 MiB | 3.32 s / 743 MiB | 3.92 s / 616 MiB |

C and Rust write as fast as Swift or faster, and mostly with less memory. The exception is the synthetic maximum object in the original encoding, which takes them 1.4 and 1.6 times Swift's time; their LZFSE encoder is slower there than Apple's. Python writes the same bytes, but its LZFSE and LZ4 encoders are pure Python, so it is 60 to 400 times slower than Swift. For bulk conversion, use C or Rust.
