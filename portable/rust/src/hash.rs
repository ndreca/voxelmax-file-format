//! CRC-32C (object files), CRC-32 (ZIP and PNG) and SHA-256 (summaries).

const fn table(polynomial: u32) -> [u32; 256] {
    let mut t = [0u32; 256];
    let mut i = 0;
    while i < 256 {
        let mut c = i as u32;
        let mut k = 0;
        while k < 8 {
            c = if c & 1 != 0 {
                (c >> 1) ^ polynomial
            } else {
                c >> 1
            };
            k += 1;
        }
        t[i] = c;
        i += 1;
    }
    t
}

/// Slicing-by-8: `t[k][b]` is the CRC of byte `b` followed by `k` zero bytes.
const fn tables(polynomial: u32) -> [[u32; 256]; 8] {
    let mut t = [table(polynomial); 8];
    let mut k = 1;
    while k < 8 {
        let mut i = 0;
        while i < 256 {
            t[k][i] = (t[k - 1][i] >> 8) ^ t[0][(t[k - 1][i] & 0xff) as usize];
            i += 1;
        }
        k += 1;
    }
    t
}

static CASTAGNOLI: [[u32; 256]; 8] = tables(0x82f6_3b78);
static IEEE: [u32; 256] = table(0xedb8_8320);

fn update(t: &[u32; 256], seed: u32, bytes: &[u8]) -> u32 {
    !bytes.iter().fold(!seed, |c, &b| {
        t[((c ^ u32::from(b)) & 0xff) as usize] ^ (c >> 8)
    })
}

fn slicing(seed: u32, bytes: &[u8]) -> u32 {
    let t = &CASTAGNOLI;
    let (words, rest) = bytes.as_chunks::<8>();
    let c = words.iter().fold(!seed, |c, w| {
        let v = c ^ u32::from_le_bytes([w[0], w[1], w[2], w[3]]);
        t[7][(v & 0xff) as usize]
            ^ t[6][(v >> 8 & 0xff) as usize]
            ^ t[5][(v >> 16 & 0xff) as usize]
            ^ t[4][(v >> 24) as usize]
            ^ t[3][usize::from(w[4])]
            ^ t[2][usize::from(w[5])]
            ^ t[1][usize::from(w[6])]
            ^ t[0][usize::from(w[7])]
    });
    update(&t[0], !c, rest)
}

const fn multiply(mut a: u32, mut b: u32) -> u32 {
    let mut p = 0;
    while a != 0 {
        if a & 0x8000_0000 != 0 {
            p ^= b;
        }
        a <<= 1;
        b = if b & 1 != 0 {
            (b >> 1) ^ 0x82f6_3b78
        } else {
            b >> 1
        };
    }
    p
}

/// `t[k][b]` is the CRC register `b << 8k` after `n` more zero bytes.
const fn zeros(n: usize) -> [[u32; 256]; 4] {
    let mut x = 1u32 << 31;
    let mut square = 1u32 << 30;
    let mut bits = n * 8;
    while bits != 0 {
        if bits & 1 != 0 {
            x = multiply(square, x);
        }
        square = multiply(square, square);
        bits >>= 1;
    }
    let mut t = [[0u32; 256]; 4];
    let mut k = 0;
    while k < 4 {
        let mut b = 0;
        while b < 256 {
            t[k][b] = multiply(x, (b as u32) << (8 * k));
            b += 1;
        }
        k += 1;
    }
    t
}

const LONG: usize = 8192;
const SHORT: usize = 256;
static LONG_ZEROS: [[u32; 256]; 4] = zeros(LONG);
static SHORT_ZEROS: [[u32; 256]; 4] = zeros(SHORT);

fn shift(t: &[[u32; 256]; 4], c: u32) -> u32 {
    t[0][(c & 0xff) as usize]
        ^ t[1][(c >> 8 & 0xff) as usize]
        ^ t[2][(c >> 16 & 0xff) as usize]
        ^ t[3][(c >> 24) as usize]
}

/// Three streams at once hide the latency of the CRC instruction; the
/// register of the first stream then moves past the other two.
#[inline(always)]
fn interleaved(
    seed: u32,
    mut bytes: &[u8],
    word: impl Fn(u32, u64) -> u32,
    byte: impl Fn(u32, u8) -> u32,
) -> u32 {
    let mut c = !seed;
    for (size, t) in [(LONG, &LONG_ZEROS), (SHORT, &SHORT_ZEROS)] {
        while bytes.len() >= 3 * size {
            let (a, rest) = bytes.split_at(size);
            let (b, rest) = rest.split_at(size);
            let (d, rest) = rest.split_at(size);
            let (mut c1, mut c2) = (0, 0);
            for ((x, y), z) in a
                .as_chunks::<8>()
                .0
                .iter()
                .zip(b.as_chunks::<8>().0)
                .zip(d.as_chunks::<8>().0)
            {
                c = word(c, u64::from_le_bytes(*x));
                c1 = word(c1, u64::from_le_bytes(*y));
                c2 = word(c2, u64::from_le_bytes(*z));
            }
            c = shift(t, shift(t, c) ^ c1) ^ c2;
            bytes = rest;
        }
    }
    let (words, rest) = bytes.as_chunks::<8>();
    for w in words {
        c = word(c, u64::from_le_bytes(*w));
    }
    for &b in rest {
        c = byte(c, b);
    }
    !c
}

#[cfg(target_arch = "aarch64")]
#[target_feature(enable = "crc")]
fn hardware(seed: u32, bytes: &[u8]) -> u32 {
    use std::arch::aarch64::{__crc32cb, __crc32cd};
    interleaved(seed, bytes, |c, w| __crc32cd(c, w), |c, b| __crc32cb(c, b))
}

#[cfg(target_arch = "x86_64")]
#[target_feature(enable = "sse4.2")]
fn hardware(seed: u32, bytes: &[u8]) -> u32 {
    use std::arch::x86_64::{_mm_crc32_u64, _mm_crc32_u8};
    interleaved(
        seed,
        bytes,
        |c, w| _mm_crc32_u64(u64::from(c), w) as u32,
        |c, b| _mm_crc32_u8(c, b),
    )
}

/// CRC-32C with the seed convention of SPEC §4: `crc32c(header, crc32c(payload, 0))`.
/// Uses the CPU's CRC32C instructions when it has them.
pub fn crc32c(bytes: &[u8], seed: u32) -> u32 {
    #[cfg(target_arch = "aarch64")]
    if std::arch::is_aarch64_feature_detected!("crc") {
        // The feature was detected at run time.
        return unsafe { hardware(seed, bytes) };
    }
    #[cfg(target_arch = "x86_64")]
    if std::arch::is_x86_feature_detected!("sse4.2") {
        // The feature was detected at run time.
        return unsafe { hardware(seed, bytes) };
    }
    slicing(seed, bytes)
}

pub fn crc32(bytes: &[u8]) -> u32 {
    update(&IEEE, 0, bytes)
}

const K: [u32; 64] = [
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
];

fn compress(h: &mut [u32; 8], block: &[u8; 64]) {
    let mut w = [0u32; 64];
    for (i, word) in block.as_chunks::<4>().0.iter().enumerate() {
        w[i] = u32::from_be_bytes(*word);
    }
    for i in 16..64 {
        let s0 = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ (w[i - 15] >> 3);
        let s1 = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16]
            .wrapping_add(s0)
            .wrapping_add(w[i - 7])
            .wrapping_add(s1);
    }
    let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut hh] = *h;
    for i in 0..64 {
        let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
        let ch = (e & f) ^ (!e & g);
        let t1 = hh
            .wrapping_add(s1)
            .wrapping_add(ch)
            .wrapping_add(K[i])
            .wrapping_add(w[i]);
        let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
        let maj = (a & b) ^ (a & c) ^ (b & c);
        hh = g;
        g = f;
        f = e;
        e = d.wrapping_add(t1);
        d = c;
        c = b;
        b = a;
        a = t1.wrapping_add(s0.wrapping_add(maj));
    }
    for (x, y) in h.iter_mut().zip([a, b, c, d, e, f, g, hh]) {
        *x = x.wrapping_add(y);
    }
}

/// SHA-256 of bytes given in pieces.
pub struct Sha256 {
    h: [u32; 8],
    block: [u8; 64],
    filled: usize,
    length: u64,
}

impl Default for Sha256 {
    fn default() -> Sha256 {
        Sha256 {
            h: [
                0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab,
                0x5be0cd19,
            ],
            block: [0; 64],
            filled: 0,
            length: 0,
        }
    }
}

impl Sha256 {
    pub fn update(&mut self, mut bytes: &[u8]) {
        self.length += bytes.len() as u64;
        if self.filled > 0 {
            let n = bytes.len().min(64 - self.filled);
            self.block[self.filled..self.filled + n].copy_from_slice(&bytes[..n]);
            self.filled += n;
            bytes = &bytes[n..];
            if self.filled < 64 {
                return;
            }
            compress(&mut self.h, &self.block);
        }
        let (blocks, rest) = bytes.as_chunks::<64>();
        for block in blocks {
            compress(&mut self.h, block);
        }
        self.block[..rest.len()].copy_from_slice(rest);
        self.filled = rest.len();
    }

    /// Lowercase hex digest.
    pub fn hex(mut self) -> String {
        let bits = self.length * 8;
        self.update(&[0x80]);
        while self.filled != 56 {
            self.update(&[0]);
        }
        self.update(&bits.to_be_bytes());
        self.h.iter().map(|x| format!("{x:08x}")).collect()
    }
}

/// Lowercase hex SHA-256.
pub fn sha256_hex(bytes: &[u8]) -> String {
    let mut sha = Sha256::default();
    sha.update(bytes);
    sha.hex()
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn known_values() {
        assert_eq!(crc32c(b"123456789", 0), 0xe306_9283);
        assert_eq!(crc32(b"123456789"), 0xcbf4_3926);
        assert_eq!(
            sha256_hex(b""),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
        );
        assert_eq!(
            sha256_hex(&[b'a'; 1000]),
            "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3"
        );
        let mut sha = Sha256::default();
        for piece in [b'a'; 1000].chunks(7) {
            sha.update(piece);
        }
        assert_eq!(sha.hex(), sha256_hex(&[b'a'; 1000]));
    }

    fn bitwise(bytes: &[u8], seed: u32) -> u32 {
        !bytes.iter().fold(!seed, |mut c, &b| {
            c ^= u32::from(b);
            for _ in 0..8 {
                c = (c >> 1) ^ (0u32.wrapping_sub(c & 1) & 0x82f6_3b78);
            }
            c
        })
    }

    #[test]
    fn interleaved_streams_match_one_stream_up_to_64_kib() {
        let mut x = 7u32;
        let bytes: Vec<u8> = (0..65536 + 8)
            .map(|_| {
                x = x.wrapping_mul(1_103_515_245).wrapping_add(12345);
                (x >> 24) as u8
            })
            .collect();
        for n in 0..=65536 {
            let (seed, b) = (
                (n as u32).wrapping_mul(0x9e37_79b9),
                &bytes[n % 8..n % 8 + n],
            );
            assert_eq!(crc32c(b, seed), slicing(seed, b), "{n}");
        }
        assert_eq!(shift(&SHORT_ZEROS, !0), !slicing(0, &[0; SHORT]));
    }

    #[test]
    fn crc32c_instructions_and_slicing_agree() {
        let mut x = 1u32;
        let mut next = || {
            x = x.wrapping_mul(1_103_515_245).wrapping_add(12345);
            x
        };
        let bytes: Vec<u8> = (0..1108).map(|_| (next() >> 24) as u8).collect();
        assert_eq!(slicing(0, b"123456789"), 0xe306_9283);
        for n in 0..=1100 {
            for k in 0..8 {
                let (seed, b) = (next() | 1, &bytes[k..k + n]);
                let want = bitwise(b, seed);
                assert_eq!(crc32c(b, seed), want);
                assert_eq!(slicing(seed, b), want);
            }
        }
    }
}
