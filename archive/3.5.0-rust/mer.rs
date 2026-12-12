//! `aurela mer`: mérőkészlet. A megadott programokat lefordítja, többször lefuttatja, és a
//! legjobb futási időt jelenti; az eredmény fájlba menthető és egy korábbi méréssel
//! összevethető (pl. a 2.0-s fordítóval készült alappal).

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::Instant;

use crate::driver::{self, Beallitas};

pub struct Parameterek {
    pub celok: Vec<PathBuf>,
    pub ismetles: usize,
    pub ment: Option<PathBuf>,
    pub osszevet: Option<PathBuf>,
    /// másik aurela fordító (pl. a telepített 2.0), amellyel a programok fordulnak
    pub fordito: Option<String>,
    /// a parancssorban kapott fordítási kapcsolók, a másik fordítónak továbbadva
    pub kapcsolok: Vec<String>,
    /// a program C++ párjának (`<könyvtár>/cpp/<név>.cpp`) mérése is
    pub cpp: bool,
}

/// A C++ pár útja: a program mellett a `cpp/<név>.cpp`.
fn cpp_par(forras: &Path) -> Option<PathBuf> {
    let p = forras.parent()?.join("cpp").join(format!("{}.cpp", nev(forras)));
    p.is_file().then_some(p)
}

/// A C++ pár fordítása: `AURELA_CXX` (alapból clang++), `-O3 -march=native -std=c++20`.
fn cpp_fordit(forras: &Path, exe: &Path) -> Result<(), String> {
    let cxx = std::env::var("AURELA_CXX").unwrap_or_else(|_| "clang++".into());
    let out = Command::new(&cxx)
        .args(["-O3", "-march=native", "-std=c++20", "-pthread"])
        .arg(forras)
        .arg("-o")
        .arg(exe)
        .output()
        .map_err(|e| format!("nem indítható a(z) '{}': {}", cxx, e))?;
    if !out.status.success() {
        return Err(String::from_utf8_lossy(&out.stderr).into_owned());
    }
    Ok(())
}

/// Ennél nagyobb arányú eltérést jelöl meg a jelentés (a mérési zaj fölötti különbség).
const KUSZOB: f64 = 0.10;

fn programok(celok: &[PathBuf]) -> Result<Vec<PathBuf>, String> {
    let mut out = Vec::new();
    for cel in celok {
        if cel.is_dir() {
            let mut fs: Vec<PathBuf> = std::fs::read_dir(cel)
                .map_err(|e| format!("nem olvasható: {}: {}", cel.display(), e))?
                .filter_map(|e| e.ok().map(|e| e.path()))
                .filter(|p| p.extension().is_some_and(|x| x == "aur"))
                .collect();
            fs.sort();
            out.extend(fs);
        } else if cel.is_file() {
            out.push(cel.clone());
        } else {
            return Err(format!("nem található: {}", cel.display()));
        }
    }
    if out.is_empty() {
        return Err("nincs mérhető program (.aur fájl) a megadott helyen".into());
    }
    Ok(out)
}

fn nev(p: &Path) -> String {
    p.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default()
}

/// Mentett mérés beolvasása: soronként `név<TAB>ezredmásodperc`, `#` a megjegyzés.
fn beolvas(p: &Path) -> Result<HashMap<String, f64>, String> {
    let s = std::fs::read_to_string(p).map_err(|e| format!("nem olvasható: {}: {}", p.display(), e))?;
    let mut m = HashMap::new();
    for l in s.lines().filter(|l| !l.starts_with('#') && !l.trim().is_empty()) {
        let hibas = || format!("{}: hibás sor: '{}'", p.display(), l);
        let (n, ms) = l.split_once('\t').ok_or_else(hibas)?;
        m.insert(n.to_string(), ms.trim().parse::<f64>().map_err(|_| hibas())?);
    }
    Ok(m)
}

fn fordit(forras: &Path, exe: &Path, dir: &Path, p: &Parameterek, b: &Beallitas) -> Result<(), String> {
    match &p.fordito {
        Some(f) => {
            let out = Command::new(f)
                .arg("build")
                .args(&p.kapcsolok)
                .arg(forras)
                .arg("-o")
                .arg(exe)
                .output()
                .map_err(|e| format!("nem indítható a(z) '{}': {}", f, e))?;
            if !out.status.success() {
                return Err(String::from_utf8_lossy(&out.stderr).into_owned());
            }
            Ok(())
        }
        None => {
            let ir = driver::compile_to_ir(forras)?;
            driver::link(&ir, &dir.join("program.ll"), exe, b)
        }
    }
}

/// A legjobb (legkisebb) futási idő ezredmásodpercben; a program kimenete eldobódik.
fn mer_egyet(exe: &Path, ismetles: usize) -> Result<f64, String> {
    let mut legjobb = f64::INFINITY;
    for _ in 0..ismetles {
        let kezdet = Instant::now();
        let st = Command::new(exe)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::piped())
            .output()
            .map_err(|e| format!("nem indítható: {}", e))?;
        let ms = kezdet.elapsed().as_secs_f64() * 1000.0;
        if !st.status.success() {
            return Err(format!("a program hibával leállt: {}", String::from_utf8_lossy(&st.stderr).trim()));
        }
        legjobb = legjobb.min(ms);
    }
    Ok(legjobb)
}

/// Visszaadja, hány program lett a küszöbnél jobban lassabb az alapnál.
pub fn futtat(p: &Parameterek, b: &Beallitas) -> Result<usize, String> {
    let fajlok = programok(&p.celok)?;
    let alap = match &p.osszevet {
        Some(f) => Some(beolvas(f)?),
        None => None,
    };
    let dir = driver::temp_dir()?;
    let exe = dir.join("mert");
    let szeles = fajlok.iter().map(|f| nev(f).chars().count()).max().unwrap_or(0).max(7);
    let cpp_fej = if p.cpp { format!("  {:>10}  {:>9}", "C++ (ms)", "Aurela/C++") } else { String::new() };
    match &alap {
        Some(_) => println!("{:<szeles$}  {:>10}  {:>10}  {:>8}{}", "program", "most (ms)", "alap (ms)", "arány", cpp_fej),
        None => println!("{:<szeles$}  {:>10}{}", "program", "idő (ms)", cpp_fej),
    }
    let cpp_exe = dir.join("mert_cpp");
    let mut cpp_osszes: Vec<f64> = Vec::new();
    let mut eredmenyek: Vec<(String, f64)> = Vec::new();
    let (mut lassabb, mut hibas) = (0usize, 0usize);
    for f in &fajlok {
        let n = nev(f);
        let ms = match fordit(f, &exe, &dir, p, b).and_then(|_| mer_egyet(&exe, p.ismetles)) {
            Ok(ms) => ms,
            Err(e) => {
                println!("{:<szeles$}  HIBA: {}", n, e.lines().next().unwrap_or(""));
                hibas += 1;
                continue;
            }
        };
        // a C++ pár (ha kérték): idő és arány; az 1 alatti arány azt jelenti, hogy az Aurela a gyorsabb
        let cpp_oszlop = if !p.cpp {
            String::new()
        } else {
            match cpp_par(f).map(|c| cpp_fordit(&c, &cpp_exe).and_then(|_| mer_egyet(&cpp_exe, p.ismetles))) {
                None => format!("  {:>10}  {:>9}", "–", "nincs pár"),
                Some(Err(e)) => format!("  C++ HIBA: {}", e.lines().next().unwrap_or("")),
                Some(Ok(c)) => {
                    cpp_osszes.push(ms / c);
                    let jel = if ms / c < 1.0 - KUSZOB { "  Aurela gyorsabb" } else if ms / c > 1.0 + KUSZOB { "  C++ gyorsabb" } else { "" };
                    // a kézzel szálakra bontott C++ változat (`<név>.szalak.cpp`), ha van
                    let szalak = cpp_par(f)
                        .map(|c| c.with_extension("szalak.cpp"))
                        .filter(|c| c.is_file())
                        .and_then(|c| cpp_fordit(&c, &cpp_exe).and_then(|_| mer_egyet(&cpp_exe, p.ismetles)).ok())
                        .map(|cs| format!("  (C++ std::thread: {:.2} ms, {:.2}x)", cs, ms / cs))
                        .unwrap_or_default();
                    format!("  {:>10.2}  {:>9.2}x{}{}", c, ms / c, jel, szalak)
                }
            }
        };
        match alap.as_ref().map(|a| a.get(&n)) {
            Some(Some(regi)) => {
                let arany = ms / regi;
                let jel = if arany > 1.0 + KUSZOB {
                    lassabb += 1;
                    "  LASSABB"
                } else if arany < 1.0 - KUSZOB {
                    "  gyorsabb"
                } else {
                    ""
                };
                println!("{:<szeles$}  {:>10.2}  {:>10.2}  {:>7.2}x{}{}", n, ms, regi, arany, jel, cpp_oszlop);
            }
            Some(None) => println!("{:<szeles$}  {:>10.2}  {:>10}  {:>8}{}", n, ms, "–", "új", cpp_oszlop),
            None => println!("{:<szeles$}  {:>10.2}{}", n, ms, cpp_oszlop),
        }
        eredmenyek.push((n, ms));
    }
    let _ = std::fs::remove_dir_all(&dir);
    if !cpp_osszes.is_empty() {
        // mértani közép: az arányok átlagolásának szokásos módja
        let kozep = (cpp_osszes.iter().map(|a| a.ln()).sum::<f64>() / cpp_osszes.len() as f64).exp();
        println!("\nAurela/C++ mértani közép: {:.2}x ({} program)", kozep, cpp_osszes.len());
    }
    if let Some(ut) = &p.ment {
        let mut s = format!(
            "# aurela mer – fordító: {}; ismétlés: {} (a legjobb idő, ms)\n",
            p.fordito.as_deref().unwrap_or(concat!("aurela ", env!("CARGO_PKG_VERSION"))),
            p.ismetles
        );
        for (n, ms) in &eredmenyek {
            s.push_str(&format!("{}\t{:.3}\n", n, ms));
        }
        std::fs::write(ut, s).map_err(|e| format!("nem írható: {}: {}", ut.display(), e))?;
        println!("\nmentve: {}", ut.display());
    }
    if alap.is_some() {
        println!(
            "\n{} program a(z) {:.0}%-os küszöbnél jobban lassabb az alapnál",
            lassabb,
            KUSZOB * 100.0
        );
    }
    if hibas > 0 {
        return Err(format!("{} program nem volt mérhető", hibas));
    }
    Ok(lassabb)
}
