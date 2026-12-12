//! Az `aurela.toml` beolvasása: a modulok további keresési útjai és a függőségek.
//!
//! ```text
//! utak = ["konyvtar"]
//!
//! [fuggosegek]
//! json = { ut = "../json" }                                  # helyi könyvtár
//! kivonat = { git = "https://example.org/kivonat.git" }      # az alapértelmezett ág feje
//! ed25519 = { git = "https://example.org/ed.git", ref = "v1.2" }   # ág, címke vagy commit
//! ```
//!
//! A függőség könyvtára a modulok keresési útjába kerül (`use json` → `<könyvtár>/json.aur`), és
//! ha neki is van `aurela.toml`-ja, annak útjai és függőségei is (tranzitívan).
//!
//! A git-függőség a gyorsítótárban (`$AURELA_GYORSITOTAR`, különben `$XDG_CACHE_HOME/aurela`
//! vagy `~/.cache/aurela`) egy tükör-tárolóba kerül, a használt commit pedig egy saját, csak
//! olvasásra szánt könyvtárba (`git archive`). A feloldott commit az `aurela.toml` melletti
//! `aurela.lock`-ba íródik: a további fordítások ezt használják (hálózat nélkül, ha már a
//! gyorsítótárban van), amíg az `aurela frissit` újra fel nem oldja.

use std::collections::{BTreeMap, HashSet};
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

#[derive(Debug, Clone, PartialEq)]
enum Forras {
    Ut(PathBuf),
    Git { url: String, ref_: Option<String> },
}

#[derive(Debug)]
struct Projekt {
    utak: Vec<PathBuf>,
    fuggosegek: Vec<(String, Forras)>,
}

/// Egy rögzített git-függőség (`aurela.lock` sora).
#[derive(Debug, Clone, PartialEq)]
struct Rogzites {
    url: String,
    ref_: String,
    commit: String,
}

const LOCK_FEJ: &str = "# aurela.lock – az aurela.toml git-függőségeinek rögzített változata.\n# Az `aurela frissit` írja újra; kézzel ne szerkeszd.\n";

/// Egy `"…"` szöveg vagy szó a sor elejéről; a maradékkal.
fn szoveg(s: &str) -> Option<(String, &str)> {
    let s = s.trim_start();
    let rest = s.strip_prefix('"')?;
    let veg = rest.find('"')?;
    Some((rest[..veg].to_string(), &rest[veg + 1..]))
}

/// `{ kulcs = "érték", … }` → kulcs–érték párok
fn sortabla(ertek: &str) -> Result<Vec<(String, String)>, String> {
    let belso = ertek
        .trim()
        .strip_prefix('{')
        .and_then(|x| x.strip_suffix('}'))
        .ok_or("a függőség leírása { … } között álljon, pl. { git = \"https://…\" }")?;
    let mut ki = Vec::new();
    let mut s = belso.trim();
    while !s.is_empty() {
        let (kulcs, rest) = s.split_once('=').ok_or("várt: kulcs = \"érték\"")?;
        let (ertek, rest) = szoveg(rest).ok_or("az érték idézőjelek között álljon")?;
        ki.push((kulcs.trim().to_string(), ertek));
        s = rest.trim_start();
        s = s.strip_prefix(',').unwrap_or(s).trim_start();
    }
    Ok(ki)
}

fn toml_olvas(dir: &Path) -> Result<Option<Projekt>, String> {
    let toml = dir.join("aurela.toml");
    let Ok(src) = fs::read_to_string(&toml) else { return Ok(None) };
    let hiba = |i: usize, m: &str| format!("{}:{}: {}", toml.display(), i + 1, m);
    let mut p = Projekt { utak: Vec::new(), fuggosegek: Vec::new() };
    let mut szakasz = String::new();
    for (i, sor) in src.lines().enumerate() {
        // megjegyzés: a # idézőjelen kívül
        let mut idezet = false;
        let mut veg = sor.len();
        for (k, c) in sor.char_indices() {
            if c == '"' {
                idezet = !idezet;
            } else if c == '#' && !idezet {
                veg = k;
                break;
            }
        }
        let sor = sor[..veg].trim();
        if sor.is_empty() {
            continue;
        }
        if let Some(nev) = sor.strip_prefix('[').and_then(|x| x.strip_suffix(']')) {
            szakasz = nev.trim().to_string();
            if szakasz != "fuggosegek" {
                return Err(hiba(i, &format!("ismeretlen szakasz: [{}] (létezik: [fuggosegek])", szakasz)));
            }
            continue;
        }
        let (kulcs, ertek) = sor.split_once('=').ok_or_else(|| hiba(i, "várt: kulcs = érték"))?;
        let (kulcs, ertek) = (kulcs.trim(), ertek.trim());
        if szakasz.is_empty() {
            match kulcs {
                "utak" => {
                    let lista = ertek
                        .strip_prefix('[')
                        .and_then(|x| x.strip_suffix(']'))
                        .ok_or_else(|| hiba(i, "az utak egy szöveglista: utak = [\"../konyvtar\"]"))?;
                    for elem in lista.split(',').map(str::trim).filter(|x| !x.is_empty()) {
                        let ut = elem
                            .strip_prefix('"')
                            .and_then(|x| x.strip_suffix('"'))
                            .ok_or_else(|| hiba(i, &format!("az út idézőjelek között álljon: {}", elem)))?;
                        p.utak.push(dir.join(ut));
                    }
                }
                // a projekt adatai (név, változat): a fordító nem használja, de lehetnek
                "nev" | "valtozat" | "verzio" | "leiras" => {}
                _ => return Err(hiba(i, &format!("ismeretlen beállítás: '{}' (létezik: nev, verzio, leiras, utak, [fuggosegek])", kulcs))),
            }
            continue;
        }
        let parok = sortabla(ertek).map_err(|m| hiba(i, &m))?;
        let kap = |k: &str| parok.iter().find(|(n, _)| n == k).map(|(_, v)| v.clone());
        if let Some((rossz, _)) = parok.iter().find(|(n, _)| !matches!(n.as_str(), "ut" | "git" | "ref")) {
            return Err(hiba(i, &format!("ismeretlen kulcs a függőségben: '{}' (létezik: ut, git, ref)", rossz)));
        }
        let forras = match (kap("ut"), kap("git")) {
            (Some(ut), None) => {
                if kap("ref").is_some() {
                    return Err(hiba(i, "a 'ref' csak git-függőséghez adható meg"));
                }
                Forras::Ut(dir.join(ut))
            }
            (None, Some(url)) => Forras::Git { url, ref_: kap("ref") },
            _ => return Err(hiba(i, "a függőség vagy helyi út (ut = \"…\"), vagy git-cím (git = \"…\")")),
        };
        if p.fuggosegek.iter().any(|(n, _)| n == kulcs) {
            return Err(hiba(i, &format!("ismétlődő függőség: '{}'", kulcs)));
        }
        p.fuggosegek.push((kulcs.to_string(), forras));
    }
    Ok(Some(p))
}

fn lock_olvas(ut: &Path) -> Result<BTreeMap<String, Rogzites>, String> {
    let mut ki = BTreeMap::new();
    let Ok(src) = fs::read_to_string(ut) else { return Ok(ki) };
    for (i, sor) in src.lines().enumerate() {
        let sor = sor.trim();
        if sor.is_empty() || sor.starts_with('#') {
            continue;
        }
        let hiba = |m: &str| format!("{}:{}: {} (az `aurela frissit` újraírja)", ut.display(), i + 1, m);
        let (nev, ertek) = sor.split_once('=').ok_or_else(|| hiba("hibás sor"))?;
        let parok = sortabla(ertek).map_err(|m| hiba(&m))?;
        let kap = |k: &str| parok.iter().find(|(n, _)| n == k).map(|(_, v)| v.clone());
        match (kap("git"), kap("commit")) {
            (Some(url), Some(commit)) => {
                ki.insert(nev.trim().to_string(), Rogzites { url, ref_: kap("ref").unwrap_or_default(), commit });
            }
            _ => return Err(hiba("várt: nev = { git = \"…\", ref = \"…\", commit = \"…\" }")),
        }
    }
    Ok(ki)
}

fn lock_ir(ut: &Path, lock: &BTreeMap<String, Rogzites>) -> Result<(), String> {
    let mut s = String::from(LOCK_FEJ);
    for (nev, r) in lock {
        s.push_str(&format!("{} = {{ git = \"{}\", ref = \"{}\", commit = \"{}\" }}\n", nev, r.url, r.ref_, r.commit));
    }
    if fs::read_to_string(ut).ok().as_deref() == Some(s.as_str()) {
        return Ok(());
    }
    fs::write(ut, s).map_err(|e| format!("nem írható: {}: {}", ut.display(), e))
}

fn gyorsitotar() -> PathBuf {
    if let Some(d) = std::env::var_os("AURELA_GYORSITOTAR") {
        return PathBuf::from(d);
    }
    if let Some(d) = std::env::var_os("XDG_CACHE_HOME") {
        return PathBuf::from(d).join("aurela");
    }
    let home = std::env::var_os("HOME").map(PathBuf::from).unwrap_or_else(|| PathBuf::from("/tmp"));
    home.join(".cache").join("aurela")
}

/// FNV-1a: a tárolócím rövid, fájlnévként használható lenyomata
fn lenyomat(s: &str) -> String {
    let mut h: u64 = 0xcbf29ce484222325;
    for b in s.bytes() {
        h ^= b as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    format!("{:016x}", h)
}

fn git(args: &[&str], hol: Option<&Path>) -> Result<String, String> {
    let mut c = Command::new("git");
    if let Some(d) = hol {
        c.arg("--git-dir").arg(d);
    }
    let ki = c.args(args).output().map_err(|e| format!("a git nem indítható (telepítve van?): {}", e))?;
    if !ki.status.success() {
        return Err(format!("git {}: {}", args.join(" "), String::from_utf8_lossy(&ki.stderr).trim()));
    }
    Ok(String::from_utf8_lossy(&ki.stdout).trim().to_string())
}

/// A tükör-tároló (szükség esetén klónozva vagy frissítve).
fn tukor(nev: &str, url: &str, frissit: bool) -> Result<PathBuf, String> {
    let alap = gyorsitotar().join("git").join(format!("{}-{}", nev, lenyomat(url)));
    let t = alap.join("tukor.git");
    if !t.exists() {
        fs::create_dir_all(&alap).map_err(|e| format!("nem hozható létre: {}: {}", alap.display(), e))?;
        eprintln!("aurela: függőség letöltése: {} ({})", nev, url);
        let ki = Command::new("git")
            .args(["clone", "--quiet", "--mirror", url])
            .arg(&t)
            .output()
            .map_err(|e| format!("a git nem indítható (telepítve van?): {}", e))?;
        if !ki.status.success() {
            let _ = fs::remove_dir_all(&t);
            return Err(format!(
                "a(z) '{}' függőség nem tölthető le ({}): {}",
                nev,
                url,
                String::from_utf8_lossy(&ki.stderr).trim()
            ));
        }
    } else if frissit {
        eprintln!("aurela: függőség frissítése: {} ({})", nev, url);
        git(&["fetch", "--quiet", "--prune", "origin", "+refs/*:refs/*"], Some(&t))
            .map_err(|e| format!("a(z) '{}' függőség nem frissíthető: {}", nev, e))?;
    }
    Ok(t)
}

/// A commit pillanatképe a gyorsítótárban (egyszer kicsomagolva).
fn pillanatkep(nev: &str, url: &str, commit: &str) -> Result<PathBuf, String> {
    let alap = gyorsitotar().join("git").join(format!("{}-{}", nev, lenyomat(url)));
    let cel = alap.join(commit);
    if cel.exists() {
        return Ok(cel);
    }
    let mut t = tukor(nev, url, false)?;
    if git(&["cat-file", "-e", &format!("{}^{{commit}}", commit)], Some(&t)).is_err() {
        // a rögzített commit nincs a tükörben: frissítés, majd újra
        t = tukor(nev, url, true)?;
        git(&["cat-file", "-e", &format!("{}^{{commit}}", commit)], Some(&t)).map_err(|_| {
            format!("a(z) '{}' függőség rögzített commitja ({}) nincs a tárolóban; `aurela frissit`", nev, commit)
        })?;
    }
    let ideigl = alap.join(format!(".{}.{}", commit, std::process::id()));
    let _ = fs::remove_dir_all(&ideigl);
    fs::create_dir_all(&ideigl).map_err(|e| format!("nem hozható létre: {}: {}", ideigl.display(), e))?;
    let archiv = Command::new("git")
        .arg("--git-dir")
        .arg(&t)
        .args(["archive", "--format=tar", commit])
        .output()
        .map_err(|e| format!("git archive: {}", e))?;
    if !archiv.status.success() {
        return Err(format!("git archive {}: {}", commit, String::from_utf8_lossy(&archiv.stderr).trim()));
    }
    let mut tar = Command::new("tar")
        .arg("-x")
        .arg("-C")
        .arg(&ideigl)
        .stdin(std::process::Stdio::piped())
        .spawn()
        .map_err(|e| format!("tar: {}", e))?;
    {
        use std::io::Write;
        tar.stdin.take().unwrap().write_all(&archiv.stdout).map_err(|e| format!("tar: {}", e))?;
    }
    if !tar.wait().map(|s| s.success()).unwrap_or(false) {
        return Err(format!("a(z) '{}' függőség nem csomagolható ki", nev));
    }
    // egyszerre több fordítás is kicsomagolhatja: aki elsőként nevezi át, azé
    if fs::rename(&ideigl, &cel).is_err() {
        let _ = fs::remove_dir_all(&ideigl);
    }
    Ok(cel)
}

/// A git-függőség commitja: a rögzített, vagy (frissítéskor / új függőségnél) a feloldott.
fn git_commit(
    nev: &str,
    url: &str,
    ref_: &Option<String>,
    lock: &mut BTreeMap<String, Rogzites>,
    frissit: bool,
) -> Result<String, String> {
    let r = ref_.clone().unwrap_or_default();
    if let Some(l) = lock.get(nev) {
        if !frissit && l.url == url && l.ref_ == r {
            return Ok(l.commit.clone());
        }
    }
    let t = tukor(nev, url, frissit || lock.contains_key(nev))?;
    let cel = if r.is_empty() { "HEAD".to_string() } else { r.clone() };
    let commit = git(&["rev-parse", "--verify", "--quiet", &format!("{}^{{commit}}", cel)], Some(&t))
        .map_err(|_| format!("a(z) '{}' függőségben nincs ilyen ág, címke vagy commit: '{}'", nev, cel))?;
    lock.insert(nev.to_string(), Rogzites { url: url.to_string(), ref_: r, commit: commit.clone() });
    Ok(commit)
}

/// Egy projekt (könyvtár) keresési útjai: az `utak`, a függőségek könyvtárai, és azok projektjei.
fn projekt_utjai(
    dir: &Path,
    lock: &mut BTreeMap<String, Rogzites>,
    frissit: bool,
    latott: &mut HashSet<PathBuf>,
    hasznalt: &mut HashSet<String>,
    ki: &mut Vec<PathBuf>,
) -> Result<(), String> {
    let kulcs = fs::canonicalize(dir).unwrap_or_else(|_| dir.to_path_buf());
    if !latott.insert(kulcs) {
        return Ok(());
    }
    let Some(p) = toml_olvas(dir)? else { return Ok(()) };
    ki.extend(p.utak);
    for (nev, forras) in &p.fuggosegek {
        let konyvtar = match forras {
            Forras::Ut(ut) => {
                if !ut.is_dir() {
                    return Err(format!(
                        "{}: a(z) '{}' függőség könyvtára nem található: {}",
                        dir.join("aurela.toml").display(),
                        nev,
                        ut.display()
                    ));
                }
                ut.clone()
            }
            Forras::Git { url, ref_ } => {
                hasznalt.insert(nev.clone());
                let commit = git_commit(nev, url, ref_, lock, frissit)?;
                pillanatkep(nev, url, &commit)?
            }
        };
        ki.push(konyvtar.clone());
        projekt_utjai(&konyvtar, lock, frissit, latott, hasznalt, ki)?;
    }
    Ok(())
}

/// A belépő fájl könyvtárából felfelé keresett `aurela.toml` szerinti további keresési utak
/// (a függőségekével együtt). `frissit`: a git-függőségek újrafeloldása (`aurela frissit`).
pub fn keresesi_utak(root: &Path, frissit: bool) -> Result<Vec<PathBuf>, String> {
    let kezdo = if root.as_os_str().is_empty() { Path::new(".") } else { root };
    let kezdo = fs::canonicalize(kezdo).unwrap_or_else(|_| kezdo.to_path_buf());
    for dir in kezdo.ancestors() {
        if !dir.join("aurela.toml").is_file() {
            continue;
        }
        let lock_ut = dir.join("aurela.lock");
        let mut lock = lock_olvas(&lock_ut)?;
        let elotte = lock.clone();
        let mut ki = Vec::new();
        let mut hasznalt = HashSet::new();
        projekt_utjai(dir, &mut lock, frissit, &mut HashSet::new(), &mut hasznalt, &mut ki)?;
        // a már nem használt rögzítések törlése
        lock.retain(|n, _| hasznalt.contains(n));
        if lock != elotte || (frissit && !lock.is_empty()) {
            lock_ir(&lock_ut, &lock)?;
        }
        return Ok(ki);
    }
    Ok(Vec::new())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn toml_elemzes() {
        let d = std::env::temp_dir().join(format!("aurela-toml-{}", std::process::id()));
        fs::create_dir_all(&d).unwrap();
        fs::write(
            d.join("aurela.toml"),
            "# projekt\nnev = \"proba\"\nutak = [\"konyvtar\"]\n\n[fuggosegek]\njson = { ut = \"../json\" }  # helyi\nk = { git = \"https://x.org/k.git#a\", ref = \"v1\" }\n",
        )
        .unwrap();
        let p = toml_olvas(&d).unwrap().unwrap();
        assert_eq!(p.utak, vec![d.join("konyvtar")]);
        assert_eq!(p.fuggosegek[0], ("json".into(), Forras::Ut(d.join("../json"))));
        assert_eq!(
            p.fuggosegek[1],
            ("k".into(), Forras::Git { url: "https://x.org/k.git#a".into(), ref_: Some("v1".into()) })
        );
        fs::write(d.join("aurela.toml"), "[fuggosegek]\nx = { ut = \"a\", git = \"b\" }\n").unwrap();
        assert!(toml_olvas(&d).unwrap_err().contains("vagy helyi út"));
        fs::write(d.join("aurela.toml"), "[mas]\n").unwrap();
        assert!(toml_olvas(&d).unwrap_err().contains("ismeretlen szakasz"));
        let _ = fs::remove_dir_all(&d);
    }
}
