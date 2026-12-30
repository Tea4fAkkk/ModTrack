//! Desktop VM17. Keep code below 2 GiB; never materialize texture/audio data.
use std::{
    env,
    fs::File,
    io::{self, Read, Seek, SeekFrom, Write},
    path::Path,
};
type R<T> = io::Result<T>;
fn valid(ok: bool, why: &str) -> R<()> {
    if ok {
        Ok(())
    } else {
        Err(io::Error::new(io::ErrorKind::InvalidData, why))
    }
}
fn u(b: &[u8], i: usize) -> usize {
    u32::from_le_bytes(b[i..i + 4].try_into().unwrap()) as usize
}
fn put(b: &mut [u8], i: usize, v: usize) {
    b[i..i + 4].copy_from_slice(&(v as u32).to_le_bytes());
}
fn read(f: &mut File, at: usize, len: usize) -> R<Vec<u8>> {
    f.seek(SeekFrom::Start(at as u64))?;
    let mut b = vec![0; len];
    f.read_exact(&mut b)?;
    Ok(b)
}
const LIMIT: usize = 96 << 20;
fn check(b: &[u8]) -> R<()> {
    valid(
        b.len() >= 18
            && b.len() <= LIMIT
            && &b[..4] == b"FORM"
            && u(b, 4) + 8 == b.len()
            && b[17] == 17,
        "expected VM17 prefix",
    )?;
    let mut off = 8;
    let mut code = 0;
    let mut tables = 0;
    let mut data = vec![];
    while off < b.len() {
        valid(off + 8 <= b.len(), "truncated chunk")?;
        let end = off + 8 + u(b, off + 4);
        valid(end <= b.len(), "invalid chunk length")?;
        let name = &b[off..off + 4];
        if name == b"CODE" || name == b"HELP" {
            data.push(off + 8..end)
        }
        if matches!(
            name,
            b"CODE"
                | b"SCPT"
                | b"STRG"
                | b"OBJT"
                | b"SPRT"
                | b"SOND"
                | b"TPAG"
                | b"ROOM"
                | b"FONT"
                | b"BGND"
                | b"PATH"
                | b"TMLN"
                | b"SHDR"
        ) {
            let size = match name {
                b"CODE" => 20,
                b"SCPT" => 8,
                _ => 4,
            };
            valid(
                end >= off + 12 && u(b, off + 8) * 4 + off + 12 <= end,
                "bad resource table",
            )?;
            for i in 0..u(b, off + 8) {
                let q = u(b, off + 12 + i * 4);
                if name == b"SPRT" && q == 0 {
                    continue;
                }
                valid(
                    q >= 8 && q + size <= b.len(),
                    "resource pointer outside metadata",
                )?;
                if name == b"STRG" {
                    valid(q + 4 + u(b, q) < b.len(), "invalid string")?
                } else if name != b"TPAG" {
                    valid(u(b, q) < b.len(), "invalid resource name")?
                }
            }
            if name == b"CODE" {
                valid(code == 0, "duplicate CODE")?;
                code = off + 8;
            }
        }
        if name == b"VARI" {
            valid(end >= off + 20, "VARI")?;
            tables |= 1;
        }
        if name == b"FUNC" {
            valid(
                end >= off + 12 && off + 12 + u(b, off + 8) * 12 <= end,
                "FUNC",
            )?;
            tables |= 2;
        }
        if name == b"SCPT" {
            tables |= 4
        }
        if name == b"STRG" {
            tables |= 8
        }
        if name == b"OBJT" {
            tables |= 16
        }
        valid(
            name != b"AUDO" && name != b"TXTR",
            "unexpected nested media",
        )?;
        off = end;
    }
    valid(
        tables == 31 && code != 0 && u(b, code) > 0,
        "missing VM tables",
    )?;
    for i in 0..u(b, code) {
        let q = u(b, code + 4 + i * 4);
        let len = u(b, q + 4);
        let pos = q as i64 + 12 + u(b, q + 12) as i32 as i64;
        valid(
            pos >= 0
                && len % 4 == 0
                && u(b, q + 16) <= len
                && (len == 0
                    || data
                        .iter()
                        .any(|s| s.start <= pos as usize && pos as usize + len <= s.end)),
            "invalid signed CODE displacement",
        )?;
    }
    Ok(())
}
fn metadata(f: &mut File) -> R<Vec<u8>> {
    let size = f.metadata()?.len() as usize;
    let h = read(f, 0, 8)?;
    valid(
        size <= u32::MAX as usize && &h[..4] == b"FORM" && u(&h, 4) + 8 == size,
        "invalid FORM",
    )?;
    let mut at = 8;
    loop {
        valid(at < LIMIT && at + 8 <= size, "missing TXTR")?;
        let head = read(f, at, 8)?;
        if &head[..4] == b"TXTR" {
            break;
        }
        at += 8 + u(&head, 4);
    }
    let mut b = read(f, 0, at)?;
    put(&mut b, 4, at - 8);
    check(&b)?;
    Ok(b)
}
// Only GM2024's 28-byte texture descriptors and length-prefixed AUDO records.
// Rebase their absolute addresses without decoding a single image or sound.
fn media(f: &mut File, mut at: usize, delta: usize, mut dest: Option<&mut File>) -> R<()> {
    let size = f.metadata()?.len() as usize;
    valid(
        size + delta <= u32::MAX as usize,
        "output exceeds 32-bit address space",
    )?;
    let mut buf = vec![0; 1024 * 1024];
    for tag in [b"TXTR", b"AUDO"] {
        let h = read(f, at, 12)?;
        let end = at + 8 + u(&h, 4);
        let n = u(&h, 8);
        valid(
            &h[..4] == tag && end <= size && n <= 100000,
            "unsupported media layout",
        )?;
        let tx = tag == b"TXTR";
        let head = 12 + n * (if tx { 32 } else { 4 });
        valid(at + head <= end, "media header too long")?;
        let mut table = read(f, at, head)?;
        let mut last = at + head;
        for i in 0..n {
            let p = 12 + 4 * i;
            let a = u(&table, p);
            put(&mut table, p, a + delta);
            if tx {
                valid(a == at + 12 + 4 * n + 28 * i, "unsupported TXTR record")?;
                let k = a - at + 24;
                let img = u(&table, k);
                if img != 0 {
                    valid(
                        img >= last && img + u(&table, k - 16) <= end,
                        "texture data out of bounds",
                    )?;
                    put(&mut table, k, img + delta);
                    last = img + u(&table, k - 16);
                }
            } else {
                valid(a >= last && a + 4 <= end, "invalid audio offset")?;
                last = a + 4 + u(&read(f, a, 4)?, 0);
                valid(last <= end, "audio data out of bounds")?;
            }
        }
        if let Some(w) = dest.as_mut() {
            w.write_all(&table)?;
            f.seek(SeekFrom::Start((at + head) as u64))?;
            let mut remain = end - at - head;
            while remain > 0 {
                let len = remain.min(buf.len());
                f.read_exact(&mut buf[..len])?;
                w.write_all(&buf[..len])?;
                remain -= len;
            }
        }
        at = end;
    }
    valid(at == size, "unexpected chunk after AUDO")
}
mod pc_texture;
fn run() -> R<()> {
    let args: Vec<_> = env::args_os().collect();
    valid(
        args.len() >= 3,
        "verify base | split base prefix | join base modified output",
    )?;
    if args.len() == 6 && (args[1] == "qoi-decode" || args[1] == "qoi-encode") {
        return pc_texture::convert(
            Path::new(&args[2]),
            Path::new(&args[3]),
            args[1] == "qoi-encode",
            args[4].to_string_lossy().parse().unwrap_or(0),
            args[5].to_string_lossy().parse().unwrap_or(0),
        );
    }
    let mut f = File::open(&args[2])?;
    let b = metadata(&mut f)?;
    let start = b.len();
    drop(b);
    if args[1] == "verify" || args[1] == "split" {
        media(&mut f, start, 0, None)?;
        if args[1] == "split" && args.len() == 4 {
            File::create_new(&args[3])?.write_all(&metadata(&mut f)?)?
        }
        println!("verified prefix={start}");
        return Ok(());
    }
    valid(
        args[1] == "join" && (args.len() == 5 || args.len() == 6),
        "invalid mode",
    )?;
    let m = Path::new(&args[3]);
    valid(
        (start as u64..=LIMIT as u64).contains(&m.metadata()?.len()),
        "invalid modified prefix size",
    )?;
    let mut patched = std::fs::read(m)?;
    check(&patched)?;
    // Maintain the original texture alignment, with a harmless padding chunk.
    let reserve = if args.len() == 6 {
        args[5].to_string_lossy().parse::<usize>().unwrap_or(0)
    } else {
        0
    };
    valid(reserve <= LIMIT, "prefix capacity exceeded")?;
    let delta = (reserve.max(patched.len() + 8) - start).next_multiple_of(128);
    valid(start + delta <= LIMIT, "prefix capacity exceeded")?;
    let pad = start + delta - patched.len() - 8;
    patched.extend_from_slice(b"HELP");
    patched.extend_from_slice(&(pad as u32).to_le_bytes());
    patched.resize(start + delta, 0);
    let total = f.metadata()?.len() as usize + delta;
    valid(total <= u32::MAX as usize, "oversized FORM")?;
    put(&mut patched, 4, total - 8);
    let mut out = File::create_new(&args[4])?;
    out.write_all(&patched)?;
    drop(patched);
    media(&mut f, start, delta, Some(&mut out))?;
    out.sync_all()?;
    drop(out);
    let mut result = File::open(&args[4])?;
    valid(
        result.metadata()?.len() == total as u64 && metadata(&mut result)?.len() == start + delta,
        "short write",
    )?;
    media(&mut result, start + delta, 0, None)?;
    println!("verified bytes={total} shift={delta}");
    Ok(())
}
fn main() {
    if let Err(e) = run() {
        eprintln!("{e}");
        std::process::exit(1)
    }
}
