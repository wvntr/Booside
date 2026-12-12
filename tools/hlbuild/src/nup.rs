//! The player's .nup package (github.com/a55uka/nup, SPEC.md v1): an unencrypted container of a Switch game's ExeFS and
//! RomFS trees, base game, updates and DLC in one file. No keys are read: the files come out as they are, unpacked to
//! the exefs/ and romfs/ folders the rest of `setup` takes, the same as nx.rs does for an .xci or .nsp. The game is the
//! base package; the newest update (in the same .nup, or in the --update .nup) gives the ExeFS and is laid over the
//! base's RomFS, file by file (SPEC 3.1.4). DLC is not read: the game runs without add-on content (nn::aoc).
//! Each file is raw or one zstd frame (ruzstd), and its SHA-256 is checked as it is written.

use rayon::prelude::*;
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};

type R<T> = Result<T, String>;

const NO_DIR: u32 = 0xFFFF_FFFF;
const KIND_BASE: u8 = 0;
const KIND_UPDATE: u8 = 1;

fn u32le(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn u64le(b: &[u8], o: usize) -> u64 {
    u64::from_le_bytes(b[o..o + 8].try_into().unwrap())
}

/// a path the setup takes as a .nup (by its name, as the launcher picks it)
pub fn is_nup(p: &str) -> bool {
    p.to_lowercase().ends_with(".nup")
}

struct Package {
    title_id: u64,
    kind: u8,
    version: u32,
    exefs: u32,
    romfs: u32,
}

struct Entry {
    name: String,
    size: u64,
    sha256: [u8; 32],
    at: u64,
    stored: u64,
    zstd: bool,
}

struct Nup {
    path: PathBuf,
    packages: Vec<Package>,
    dirs: Vec<(String, u32, u32)>, // name, first child slot, child count
    files: Vec<Entry>,
    children: Vec<u32>,
}

impl Nup {
    /// the superblock and the TOC, checked as SPEC 6.1 asks: its SHA-256, and every offset against the file
    fn open(path: &Path) -> R<Nup> {
        let e = |m: &str| format!("{}: {}", path.display(), m);
        let mut f = File::open(path).map_err(|x| e(&x.to_string()))?;
        let len = f.metadata().map_err(|x| e(&x.to_string()))?.len();
        let mut sb = [0u8; 0x80];
        f.read_exact(&mut sb).map_err(|_| e("not a .nup package (too short)"))?;
        if &sb[0..3] != b"NUP" {
            return Err(e("not a .nup package"));
        }
        if sb[3] != 1 {
            return Err(e(&format!("a .nup of format version {}; this build reads version 1", sb[3])));
        }
        let (toc_off, toc_size, blob, file_size) = (u64le(&sb, 0x08), u64le(&sb, 0x10), u64le(&sb, 0x38), u64le(&sb, 0x40));
        if file_size != len {
            return Err(e(&format!("cut short or damaged ({} bytes, the package says {})", len, file_size)));
        }
        if toc_off < 0x80 || toc_off.checked_add(toc_size).map_or(true, |end| end > blob || end > len) || toc_size > 1 << 31 {
            return Err(e("damaged (the table of contents is out of place)"));
        }
        if u32le(&sb, 0x4C) != 0 {
            return Err(e("uses features this build does not read (unknown flags)"));
        }
        let mut toc = vec![0u8; toc_size as usize];
        f.seek(SeekFrom::Start(toc_off)).and_then(|_| f.read_exact(&mut toc)).map_err(|x| e(&x.to_string()))?;
        if Sha256::digest(&toc)[..] != sb[0x18..0x38] {
            return Err(e("damaged (the table of contents' SHA-256 does not match)"));
        }
        if toc.len() < 48 || &toc[0..4] != b"TOC\x01" {
            return Err(e("damaged (no table of contents)"));
        }
        let (np, nd, nf) = (u32le(&toc, 4) as usize, u64le(&toc, 8) as usize, u64le(&toc, 16) as usize);
        let (pool_off, pool_size) = (u64le(&toc, 24) as usize, u64le(&toc, 32) as usize);
        let need = np
            .checked_mul(0x40)
            .and_then(|a| nd.checked_mul(0x18).and_then(|b| a.checked_add(b)))
            .and_then(|a| nf.checked_mul(0x50).and_then(|b| a.checked_add(b)))
            .and_then(|a| a.checked_add(48));
        let Some(need) = need.filter(|&n| n <= pool_off && pool_off.saturating_add(pool_size) <= toc.len()) else {
            return Err(e("damaged (table of contents out of bounds)"));
        };
        if np != u32le(&sb, 0x48) as usize || (pool_off - need) % 4 != 0 {
            return Err(e("damaged (table of contents does not add up)"));
        }
        let pool = &toc[pool_off..pool_off + pool_size];
        let name = |off: u32, ln: u32| -> R<String> {
            let s = pool.get(off as usize..off as usize + ln as usize).ok_or_else(|| e("damaged (a name out of bounds)"))?;
            Ok(String::from_utf8_lossy(s).into_owned())
        };
        let mut pos = 48;
        let mut packages = Vec::new();
        for _ in 0..np {
            let p = &toc[pos..pos + 0x40];
            if p[0x19] & !1 != 0 || p[0x18] >= 5 {
                return Err(e("uses features this build does not read (unknown package kind or flags)"));
            }
            packages.push(Package { title_id: u64le(p, 0), exefs: u32le(p, 0x0C), romfs: u32le(p, 0x10), version: u32le(p, 0x14), kind: p[0x18] });
            pos += 0x40;
        }
        let mut dirs = Vec::new();
        for _ in 0..nd {
            let d = &toc[pos..pos + 0x18];
            dirs.push((name(u32le(d, 0), u32le(d, 4))?, u32le(d, 8), u32le(d, 12)));
            pos += 0x18;
        }
        let mut files = Vec::new();
        for _ in 0..nf {
            let r = &toc[pos..pos + 0x50];
            let x = Entry {
                name: name(u32le(r, 0), u32le(r, 4))?,
                size: u64le(r, 8),
                at: u64le(r, 16),
                stored: u64le(r, 24),
                sha256: r[32..64].try_into().unwrap(),
                zstd: match r[64] {
                    0 => false,
                    1 => true,
                    c => return Err(e(&format!("a file stored with codec {}, which this build does not read", c))),
                },
            };
            if x.size > 0 && (x.at < blob || x.at.checked_add(x.stored).map_or(true, |end| end > len)) {
                return Err(e(&format!("damaged ({} lies outside the file)", x.name)));
            }
            files.push(x);
            pos += 0x50;
        }
        let children: Vec<u32> = toc[pos..pool_off].chunks_exact(4).map(|c| u32le(c, 0)).collect();
        for &(_, first, count) in &dirs {
            if first as usize + count as usize > children.len() {
                return Err(e("damaged (a folder out of bounds)"));
            }
        }
        if children.iter().any(|&c| c as usize >= nd + nf)
            || packages.iter().any(|p| [p.exefs, p.romfs].iter().any(|&d| d != NO_DIR && d as usize >= nd))
        {
            return Err(e("damaged (a folder out of bounds)"));
        }
        Ok(Nup { path: path.to_path_buf(), packages, dirs, files, children })
    }

    /// every file under a folder: (its path below it, its index in files)
    fn tree(&self, dir: u32, out: &mut Vec<(String, usize)>) {
        self.walk(dir, "", out, 0)
    }
    fn walk(&self, dir: u32, prefix: &str, out: &mut Vec<(String, usize)>, depth: usize) {
        if depth > 64 {
            return; // a folder inside itself in a damaged package: never loop
        }
        let (_, first, count) = self.dirs[dir as usize];
        for &id in &self.children[first as usize..(first + count) as usize] {
            let nd = self.dirs.len();
            let label = if (id as usize) < nd { &self.dirs[id as usize].0 } else { &self.files[id as usize - nd].name };
            if label.is_empty() || label == "." || label == ".." || label.contains(['/', '\\', ':']) {
                continue; // a name is a label, never a path (SPEC 6.1)
            }
            let p = if prefix.is_empty() { label.clone() } else { format!("{}/{}", prefix, label) };
            if (id as usize) < nd {
                self.walk(id, &p, out, depth + 1);
            } else {
                out.push((p, id as usize - nd));
            }
        }
    }

    fn newest(&self, kind: u8) -> Option<&Package> {
        self.packages.iter().filter(|p| p.kind == kind).max_by_key(|p| p.version)
    }

    /// one file to `to`, decompressed and checked against its SHA-256
    fn write(&self, i: usize, to: &Path) -> R<()> {
        let x = &self.files[i];
        let e = |m: String| format!("{}: {}: {}", self.path.display(), x.name, m);
        if let Some(p) = to.parent() {
            fs::create_dir_all(p).map_err(|m| format!("{}: {}", p.display(), m))?;
        }
        let mut w = std::io::BufWriter::with_capacity(1 << 20, File::create(to).map_err(|m| format!("{}: {}", to.display(), m))?);
        let mut h = Sha256::new();
        let mut done = 0u64;
        if x.size > 0 {
            let mut f = File::open(&self.path).map_err(|m| e(m.to_string()))?;
            f.seek(SeekFrom::Start(x.at)).map_err(|m| e(m.to_string()))?;
            let stored = f.take(x.stored);
            let mut r: Box<dyn Read> = if x.zstd {
                Box::new(ruzstd::decoding::StreamingDecoder::new(stored).map_err(|m| e(m.to_string()))?)
            } else {
                Box::new(stored)
            };
            let mut buf = vec![0u8; 4 << 20];
            loop {
                let n = r.read(&mut buf).map_err(|m| e(m.to_string()))?;
                if n == 0 {
                    break;
                }
                done += n as u64;
                if done > x.size {
                    break;
                }
                h.update(&buf[..n]);
                w.write_all(&buf[..n]).map_err(|m| format!("{}: {}", to.display(), m))?;
            }
        }
        if done != x.size || h.finalize()[..] != x.sha256 {
            return Err(e("damaged (its contents do not match the package's SHA-256)".into()));
        }
        w.flush().map_err(|m| format!("{}: {}", to.display(), m))
    }
}

/// the files of a folder of a package, keyed by their path below it
fn files_of(n: &Nup, dir: u32) -> Vec<(String, usize)> {
    let mut v = Vec::new();
    if dir != NO_DIR {
        n.tree(dir, &mut v);
    }
    v
}

/// the update to use: the newest one in `update` (a .nup of the update, or of the game with its update), else the
/// newest one in the game's own .nup
fn pick_update<'a>(game: Option<&'a Nup>, update: Option<&'a Nup>) -> R<Option<(&'a Nup, &'a Package)>> {
    if let Some(u) = update {
        return match u.newest(KIND_UPDATE) {
            Some(p) => Ok(Some((u, p))),
            None => Err(format!("{}: no update in it (a .nup of the base game only?)", u.path.display())),
        };
    }
    Ok(game.and_then(|g| g.newest(KIND_UPDATE).map(|p| (g, p))))
}

/// `game` (.nup) and optional `update` (.nup) to out/exefs and out/romfs, as an extracted dump has them
pub fn unpack(game: &Path, update: Option<&Path>, out: &Path, say: &(dyn Fn(String) + Sync)) -> R<()> {
    let g = Nup::open(game)?;
    let u = update.map(Nup::open).transpose()?;
    let Some(base) = g.newest(KIND_BASE) else {
        return Err(if g.newest(KIND_UPDATE).is_some() {
            format!("{}: this .nup only holds an update (no base game); pass the base game as --dump and this file as --update", game.display())
        } else {
            format!("{}: no base game in it (a .nup of DLC only?)", game.display())
        });
    };
    let upd = pick_update(Some(&g), u.as_ref())?;
    match &upd {
        Some((n, p)) if p.title_id & !0xFFF != base.title_id & !0xFFF => {
            return Err(format!("{}: its update {:016X} is not for this game ({:016X})", n.path.display(), p.title_id, base.title_id))
        }
        Some((n, p)) => say(format!("  .nup: base game {:016X} with its update v{} from {}", base.title_id, p.version, n.path.display())),
        None => say(format!("  .nup: base game {:016X}, no update in it: the package itself has to be the supported version", base.title_id)),
    }
    // the ExeFS: the update's when there is one (an update's program is whole), else the game's
    let (en, ep) = upd.map(|(n, p)| (n, p)).filter(|(_, p)| p.exefs != NO_DIR).unwrap_or((&g, base));
    let mut todo: Vec<(&Nup, usize, PathBuf)> = Vec::new();
    for (p, i) in files_of(en, ep.exefs) {
        todo.push((en, i, out.join("exefs").join(p)));
    }
    // the RomFS: the base's, with the update's files laid over it
    let mut romfs: BTreeMap<String, (&Nup, usize)> = files_of(&g, base.romfs).into_iter().map(|(p, i)| (p, (&g, i))).collect();
    if let Some((n, p)) = upd {
        romfs.extend(files_of(n, p.romfs).into_iter().map(|(path, i)| (path, (n, i))));
    }
    for (p, (n, i)) in romfs {
        todo.push((n, i, out.join("romfs").join(p)));
    }
    write_all(&todo, say)
}

/// an update .nup laid over a game already unpacked to out/ (from an .xci or .nsp, by nx.rs): its ExeFS replaces the
/// game's, its RomFS files replace or join the game's
pub fn apply_update(update: &Path, out: &Path, say: &(dyn Fn(String) + Sync)) -> R<()> {
    let u = Nup::open(update)?;
    let Some((n, p)) = pick_update(None, Some(&u))? else { unreachable!() };
    say(format!("  .nup: the update v{} from {}", p.version, update.display()));
    let mut todo: Vec<(&Nup, usize, PathBuf)> = Vec::new();
    if p.exefs != NO_DIR {
        let _ = fs::remove_dir_all(out.join("exefs"));
        todo.extend(files_of(n, p.exefs).into_iter().map(|(path, i)| (n, i, out.join("exefs").join(path))));
    }
    todo.extend(files_of(n, p.romfs).into_iter().map(|(path, i)| (n, i, out.join("romfs").join(path))));
    write_all(&todo, say)
}

fn write_all(todo: &[(&Nup, usize, PathBuf)], say: &(dyn Fn(String) + Sync)) -> R<()> {
    let total: u64 = todo.iter().map(|(n, i, _)| n.files[*i].size).sum();
    say(format!("  unpacking {} files, {:.1} GB", todo.len(), total as f64 / 1e9));
    let done = AtomicUsize::new(0);
    todo.par_iter().try_for_each(|(n, i, to)| -> R<()> {
        n.write(*i, to)?;
        let d = done.fetch_add(1, Ordering::Relaxed) + 1;
        if d % 40 == 0 {
            say(format!("  {} of {} files", d, todo.len()));
        }
        Ok(())
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    /// a .nup as SPEC.md lays it out, raw extents: packages of (title id, kind, version, exefs files, romfs files)
    fn build(pkgs: &[(u64, u8, u32, &[(&str, &[u8])], &[(&str, &[u8])])]) -> Vec<u8> {
        let mut pool = Vec::new();
        let mut name = |s: &str| {
            let o = pool.len() as u32;
            pool.extend_from_slice(s.as_bytes());
            (o, s.len() as u32)
        };
        // dirs: per package root, exefs, romfs (romfs files may be "a/b": one level of sub-folder each)
        let mut dirs: Vec<((u32, u32), Vec<u32>)> = Vec::new(); // name, child node ids (files as dir_count + index, patched below)
        let mut files: Vec<((u32, u32), Vec<u8>)> = Vec::new();
        let mut recs = Vec::new();
        enum Node {
            D(usize),
            F(usize),
        }
        let mut tree: Vec<Vec<Node>> = Vec::new();
        for (tid, kind, ver, exefs, romfs) in pkgs {
            let root = dirs.len();
            dirs.push((name(""), vec![]));
            tree.push(vec![]);
            let mut sub = |label: &str, list: &[(&str, &[u8])], dirs: &mut Vec<_>, tree: &mut Vec<Vec<Node>>, files: &mut Vec<_>| {
                let d = dirs.len();
                dirs.push((name(label), vec![]));
                tree.push(vec![]);
                tree[root].push(Node::D(d));
                for (p, data) in list {
                    let (parent, leaf) = match p.split_once('/') {
                        Some((a, b)) => {
                            let s = dirs.len();
                            dirs.push((name(a), vec![]));
                            tree.push(vec![]);
                            tree[d].push(Node::D(s));
                            (s, b)
                        }
                        None => (d, *p),
                    };
                    files.push((name(leaf), data.to_vec()));
                    tree[parent].push(Node::F(files.len() - 1));
                }
                d as u32
            };
            let e = if exefs.is_empty() { NO_DIR } else { sub("exefs", exefs, &mut dirs, &mut tree, &mut files) };
            let r = sub("romfs", romfs, &mut dirs, &mut tree, &mut files);
            recs.push((*tid, root as u32, e, r, *ver, *kind));
        }
        let nd = dirs.len();
        let mut children = Vec::new();
        let mut slots = Vec::new();
        for t in &tree {
            slots.push((children.len() as u32, t.len() as u32));
            for n in t {
                children.push(match n {
                    Node::D(d) => *d as u32,
                    Node::F(f) => (nd + f) as u32,
                });
            }
        }
        let toc_len = 48 + recs.len() * 0x40 + nd * 0x18 + files.len() * 0x50 + children.len() * 4 + pool.len();
        let blob = (0x80 + toc_len + 15) & !15;
        let mut body = Vec::new();
        let mut toc = Vec::new();
        toc.extend_from_slice(b"TOC\x01");
        toc.extend_from_slice(&(recs.len() as u32).to_le_bytes());
        for v in [nd as u64, files.len() as u64, (toc_len - pool.len()) as u64, pool.len() as u64, 0] {
            toc.extend_from_slice(&v.to_le_bytes());
        }
        for (tid, root, e, r, ver, kind) in &recs {
            let mut p = vec![0u8; 0x40];
            p[0..8].copy_from_slice(&tid.to_le_bytes());
            p[8..12].copy_from_slice(&root.to_le_bytes());
            p[12..16].copy_from_slice(&e.to_le_bytes());
            p[16..20].copy_from_slice(&r.to_le_bytes());
            p[20..24].copy_from_slice(&ver.to_le_bytes());
            p[24] = *kind;
            toc.extend_from_slice(&p);
        }
        for (i, ((o, l), _)) in dirs.iter().enumerate() {
            for v in [*o, *l, slots[i].0, slots[i].1] {
                toc.extend_from_slice(&v.to_le_bytes());
            }
            toc.extend_from_slice(&[0; 8]);
        }
        for ((o, l), data) in &files {
            let at = if data.is_empty() { 0 } else { (blob + body.len()) as u64 };
            let mut r = vec![0u8; 0x50];
            r[0..4].copy_from_slice(&o.to_le_bytes());
            r[4..8].copy_from_slice(&l.to_le_bytes());
            r[8..16].copy_from_slice(&(data.len() as u64).to_le_bytes());
            r[16..24].copy_from_slice(&at.to_le_bytes());
            r[24..32].copy_from_slice(&(data.len() as u64).to_le_bytes());
            r[32..64].copy_from_slice(&Sha256::digest(data));
            toc.extend_from_slice(&r);
            body.extend_from_slice(data);
            while body.len() % 16 != 0 {
                body.push(0);
            }
        }
        for c in &children {
            toc.extend_from_slice(&c.to_le_bytes());
        }
        toc.extend_from_slice(&pool);
        let mut f = vec![0u8; 0x80];
        f[0..4].copy_from_slice(b"NUP\x01");
        f[4..6].copy_from_slice(&0x80u16.to_le_bytes());
        f[6..8].copy_from_slice(&1u16.to_le_bytes());
        f[8..16].copy_from_slice(&0x80u64.to_le_bytes());
        f[16..24].copy_from_slice(&(toc.len() as u64).to_le_bytes());
        f[24..56].copy_from_slice(&Sha256::digest(&toc));
        f[56..64].copy_from_slice(&(blob as u64).to_le_bytes());
        f[72..76].copy_from_slice(&(recs.len() as u32).to_le_bytes());
        f.extend_from_slice(&toc);
        f.resize(blob, 0);
        f.extend_from_slice(&body);
        let n = f.len() as u64;
        f[64..72].copy_from_slice(&n.to_le_bytes());
        f
    }

    fn tmp(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("hlbuild-nup-{}-{}", tag, std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    const TID: u64 = 0x0100_DCA0_064A_6000;

    #[test]
    fn base_with_update_lays_the_update_over_the_base() {
        let t = tmp("merged");
        let pkg = build(&[
            (TID, KIND_BASE, 0, &[("main", b"base main"), ("main.npdm", b"npdm")], &[("a.pkz", b"base a"), ("movie/m.mp4", b"movie")]),
            (TID | 0x800, KIND_UPDATE, 0x40000, &[("main", b"new main")], &[("a.pkz", b"new a"), ("b.pkz", b"new b")]),
        ]);
        fs::write(t.join("game.nup"), pkg).unwrap();
        unpack(&t.join("game.nup"), None, &t.join("out"), &|_| {}).unwrap();
        let r = |p: &str| fs::read(t.join("out").join(p)).unwrap();
        assert_eq!(r("exefs/main"), b"new main");
        assert!(!t.join("out/exefs/main.npdm").exists()); // the update's ExeFS is whole: nothing of the base's
        assert_eq!(r("romfs/a.pkz"), b"new a");
        assert_eq!(r("romfs/b.pkz"), b"new b");
        assert_eq!(r("romfs/movie/m.mp4"), b"movie");
        fs::remove_dir_all(&t).unwrap();
    }

    #[test]
    fn base_only_then_update_from_a_second_nup() {
        let t = tmp("second");
        fs::write(t.join("game.nup"), build(&[(TID, KIND_BASE, 0, &[("main", b"base main")], &[("a.pkz", b"base a")])])).unwrap();
        fs::write(t.join("upd.nup"), build(&[(TID | 0x800, KIND_UPDATE, 0x40000, &[("main", b"new main")], &[("a.pkz", b"new a")])])).unwrap();
        unpack(&t.join("game.nup"), None, &t.join("a"), &|_| {}).unwrap();
        assert_eq!(fs::read(t.join("a/exefs/main")).unwrap(), b"base main");
        unpack(&t.join("game.nup"), Some(&t.join("upd.nup")), &t.join("b"), &|_| {}).unwrap();
        assert_eq!(fs::read(t.join("b/exefs/main")).unwrap(), b"new main");
        assert_eq!(fs::read(t.join("b/romfs/a.pkz")).unwrap(), b"new a");
        // the update over a game nx.rs unpacked
        apply_update(&t.join("upd.nup"), &t.join("a"), &|_| {}).unwrap();
        assert_eq!(fs::read(t.join("a/exefs/main")).unwrap(), b"new main");
        // a base-only .nup as --update, and an update-only .nup as --dump: plain refusals
        assert!(unpack(&t.join("game.nup"), Some(&t.join("game.nup")), &t.join("c"), &|_| {}).unwrap_err().contains("no update in it"));
        assert!(unpack(&t.join("upd.nup"), None, &t.join("c"), &|_| {}).unwrap_err().contains("only holds an update"));
        fs::remove_dir_all(&t).unwrap();
    }

    #[test]
    fn a_damaged_package_is_refused() {
        let t = tmp("bad");
        let mut pkg = build(&[(TID, KIND_BASE, 0, &[("main", b"base main")], &[("a.pkz", b"base a")])]);
        fs::write(t.join("ok.nup"), &pkg).unwrap();
        assert!(Nup::open(&t.join("ok.nup")).is_ok());
        let at = pkg.windows(6).rposition(|w| w == b"base a").unwrap(); // in a file's contents: its SHA-256 no longer matches
        pkg[at] ^= 1;
        fs::write(t.join("data.nup"), &pkg).unwrap();
        assert!(unpack(&t.join("data.nup"), None, &t.join("o"), &|_| {}).unwrap_err().contains("SHA-256"));
        pkg[0x90] ^= 1; // in the table of contents
        fs::write(t.join("toc.nup"), &pkg).unwrap();
        assert!(Nup::open(&t.join("toc.nup")).err().unwrap().contains("SHA-256"));
        fs::write(t.join("x.nup"), b"PK\x03\x04 not a nup").unwrap();
        assert!(Nup::open(&t.join("x.nup")).is_err());
        fs::remove_dir_all(&t).unwrap();
    }

    #[test]
    fn nup_names() {
        assert!(is_nup("C:/games/Luigi.NUP") && is_nup("game.nup") && !is_nup("game.nsp") && !is_nup("nup"));
    }
}
