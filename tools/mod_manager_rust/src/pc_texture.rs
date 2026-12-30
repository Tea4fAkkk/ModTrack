//! GameMaker's little-endian QOI variant. RGBA input/output. bzip handled by caller.
use super::{u, valid, R};
use std::{
    fs::{metadata, File},
    io::{Read, Write},
    path::Path,
};
fn hash(p: [u8; 4]) -> usize {
    ((p[0] ^ p[1] ^ p[2] ^ p[3]) & 63) as usize
}
fn sign(n: u32, bits: u32) -> u8 {
    let shift = 32 - bits;
    (((n << shift) as i32) >> shift) as u8
}
fn decode(bytes: &[u8], pixels: usize, out: &mut impl Write) -> R<()> {
    valid(
        bytes.len() >= 12 && &bytes[0..4] == b"fioq" && u(bytes, 8) == bytes.len() - 12,
        "invalid texture header",
    )?;
    let mut iter = bytes[12..].iter().copied();
    let mut next = || {
        iter.next()
            .map(u32::from)
            .ok_or_else(|| std::io::Error::new(std::io::ErrorKind::UnexpectedEof, "short QOI"))
    };
    let mut left = pixels;
    let mut p = [0u8, 0, 0, 255];
    let mut cache = [[0u8; 4]; 64];
    while left > 0 {
        let tag = next()?;
        let mut n = 1;
        match tag {
            0..=63 => p = cache[tag as usize],
            64..=95 => n = 1 + (tag as usize & 31),
            96..=127 => n = 33 + (((tag as usize & 31) << 8) | next()? as usize),
            128..=239 => {
                let (packed, fields, other, first) = if tag < 192 {
                    (tag, 3, 2, 2)
                } else if tag < 224 {
                    (tag << 8 | next()?, 3, 4, 5)
                } else {
                    (tag << 16 | next()? << 8 | next()?, 4, 5, 5)
                };
                for i in 0..fields {
                    p[i] = p[i].wrapping_add(sign(
                        packed >> ((fields - i - 1) as u32 * other),
                        if i == 0 { first } else { other },
                    ));
                }
            }
            _ => {
                for (i, v) in p.iter_mut().enumerate() {
                    if tag & (8 >> i) != 0 {
                        *v = next()? as u8;
                    }
                }
            }
        }
        valid(n <= left, "QOI run overflow")?;
        cache[hash(p)] = p;
        for _ in 0..n {
            out.write_all(&p)?;
        }
        left -= n;
    }
    Ok(())
}
pub fn convert(src: &Path, dst: &Path, encode: bool, w: usize, h: usize) -> R<()> {
    valid(
        w > 0 && h > 0 && w <= 8192 && h <= 8192 && w * h <= 16777216,
        "unsupported texture size",
    )?;
    let len = metadata(src)?.len() as usize;
    valid(len <= w * h * 5 + 64, "input too large")?;
    let mut out = std::io::BufWriter::new(File::create_new(dst)?);
    if !encode {
        let b = std::fs::read(src)?;
        valid(
            b.len() >= 12
                && b[4..6] == (w as u16).to_le_bytes()
                && b[6..8] == (h as u16).to_le_bytes(),
            "invalid QOI dimensions",
        )?;
        decode(&b, w * h, &mut out)?;
    } else {
        use std::io::{Seek, SeekFrom};
        valid(len == w * h * 4, "wrong pixel count")?;
        let mut input = std::io::BufReader::new(File::open(src)?);
        out.write_all(b"fioq")?;
        out.write_all(&(w as u16).to_le_bytes())?;
        out.write_all(&(h as u16).to_le_bytes())?;
        out.write_all(&[0; 4])?;
        let mut p = [0, 0, 0, 255u8];
        let mut cache = [[0u8; 4]; 64];
        let mut run = 0usize;
        for i in 0..w * h {
            let mut a = [0; 4];
            input.read_exact(&mut a)?;
            if p == a {
                run += 1;
            }
            if run > 0 && (p != a || run == 8224 || i + 1 == w * h) {
                if run <= 32 {
                    out.write_all(&[64 + (run - 1) as u8])?
                } else {
                    out.write_all(&(0x6000u16 + (run - 33) as u16).to_be_bytes())?;
                }
                cache[hash(p)] = p;
                run = 0;
            }
            if p == a {
                continue;
            }
            let ix = hash(a);
            if cache[ix] == a {
                out.write_all(&[ix as u8])?;
            } else {
                let mut mask = 240u8;
                for c in 0..4 {
                    if a[c] != p[c] {
                        mask |= 8 >> c;
                    }
                }
                out.write_all(&[mask])?;
                for c in 0..4 {
                    if a[c] != p[c] {
                        out.write_all(&[a[c]])?;
                    }
                }
                cache[ix] = a;
            }
            p = a;
        }
        let size = (out.stream_position()? - 12) as u32;
        out.seek(SeekFrom::Start(8))?;
        out.write_all(&size.to_le_bytes())?;
    }
    out.flush()
}
