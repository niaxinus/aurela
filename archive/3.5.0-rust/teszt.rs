//! `aurela teszt`: a forrásban lévő `test "név"` blokkok lefordítása és futtatása.
//!
//! A belépő fájl tesztblokkjai `async fn … -> !` függvényekké alakulnak, a `main` helyére pedig
//! egy futtató kerül, amely a parancssorban kapott sorszámú tesztet hajtja végre. Minden teszt
//! külön folyamatban fut, így egy futásidejű hiba (pl. határsértés) csak azt az egy tesztet
//! buktatja el.

use std::path::{Path, PathBuf};
use std::process::Command;

use crate::ast::{Function, Item, TypeExpr, TypeExprKind};
use crate::driver::{self, Beallitas};
use crate::loader::{self, SourceModule};
use crate::{lexer, parser};

/// A sikertelen teszt üzenete előtt ez a sor áll a program kimenetén.
const JELZO: &str = "@@aurela-teszt-hiba@@";

pub struct Eredmeny {
    pub sikeres: usize,
    pub hibas: usize,
}

/// A belépő modul tesztblokkjainak függvénnyé alakítása; visszaadja a tesztek nevét.
fn atalakit(modules: &mut [SourceModule]) -> Vec<String> {
    let entry = modules.last_mut().expect("legalább a belépő modul be van töltve");
    let mut nevek = Vec::new();
    let mut items = Vec::new();
    for item in std::mem::take(&mut entry.ast.items) {
        match item {
            Item::Test(t) => {
                items.push(Item::Function(Function {
                    name: format!("__teszt_{}", nevek.len()),
                    params: Vec::new(),
                    ret: Some(TypeExpr { kind: TypeExprKind::Fallible(None, None), pos: t.pos }),
                    body: t.body,
                    public: false,
                    is_async: true,
                    bpf: None,
                    tipus_parameterek: Vec::new(),
                    megkotesek: Vec::new(),
                    pos: t.pos,
                }));
                nevek.push(t.name);
            }
            // a program saját main-je helyett a tesztfuttató lesz a belépési pont
            Item::Function(f) if f.name == "main" => {}
            other => items.push(other),
        }
    }
    let mut futtato = String::from(
        "use io as __tio\nfn main()\n    __a := __tio.argumentumok()\n    __i := -1\n    if len(__a) == 1\n        __i = __a[0].egesz() else => -1\n",
    );
    for i in 0..nevek.len() {
        futtato.push_str(&format!(
            "    if __i == {i}\n        await __teszt_{i}() else __e =>\n            __tio.print(\"{JELZO}\")\n            __tio.print(__e)\n            __tio.kilep(1)\n"
        ));
    }
    let parsed = lexer::lex(&futtato)
        .and_then(|t| parser::parse_src(t, &futtato))
        .expect("a tesztfuttató forrása érvényes");
    entry.ast.uses.extend(parsed.uses);
    items.extend(parsed.items);
    entry.ast.items = items;
    nevek
}

/// Van-e a fájlban tesztblokk (gyors szöveges előszűrés a könyvtárbejáráshoz).
fn van_teszt(file: &Path) -> bool {
    std::fs::read_to_string(file)
        .map(|s| s.lines().any(|l| l.starts_with("test \"")))
        .unwrap_or(false)
}

fn aur_fajlok(dir: &Path, out: &mut Vec<PathBuf>) {
    let Ok(rd) = std::fs::read_dir(dir) else { return };
    let mut entries: Vec<PathBuf> = rd.filter_map(|e| e.ok().map(|e| e.path())).collect();
    entries.sort();
    for p in entries {
        let name = p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        if p.is_dir() {
            if !name.starts_with('.') && name != "target" {
                aur_fajlok(&p, out);
            }
        } else if name.ends_with(".aur") && van_teszt(&p) {
            out.push(p);
        }
    }
}

/// A célok (fájlok és könyvtárak) tesztjeinek futtatása. Könyvtárnál a modulok gyökere maga a
/// könyvtár, fájlnál a fájl könyvtára.
pub fn futtat(celok: &[PathBuf], szuro: Option<&str>, b: &Beallitas) -> Result<Eredmeny, String> {
    let mut fajlok: Vec<(PathBuf, PathBuf)> = Vec::new();
    for cel in celok {
        if cel.is_dir() {
            let mut talalt = Vec::new();
            aur_fajlok(cel, &mut talalt);
            fajlok.extend(talalt.into_iter().map(|f| (f, cel.clone())));
        } else if cel.is_file() {
            let root = cel.parent().map(Path::to_path_buf).unwrap_or_default();
            fajlok.push((cel.clone(), root));
        } else {
            return Err(format!("nem található: {}", cel.display()));
        }
    }
    let mut ossz = Eredmeny { sikeres: 0, hibas: 0 };
    let dir = driver::temp_dir()?;
    for (fajl, root) in &fajlok {
        fajl_tesztjei(fajl, root, szuro, b, &dir, &mut ossz);
    }
    let _ = std::fs::remove_dir_all(&dir);
    let db = ossz.sikeres + ossz.hibas;
    if db == 0 {
        println!("nincs futtatható teszt");
    } else {
        println!("\n{} teszt: {} sikeres, {} hibás", db, ossz.sikeres, ossz.hibas);
    }
    Ok(ossz)
}

fn behuz(szoveg: &str) -> String {
    szoveg.trim_end().lines().map(|l| format!("        {}\n", l)).collect()
}

fn fajl_tesztjei(fajl: &Path, root: &Path, szuro: Option<&str>, b: &Beallitas, dir: &Path, ossz: &mut Eredmeny) {
    println!("{}", fajl.display());
    let exe = dir.join("teszt");
    let forditas = loader::load_from(fajl, root).and_then(|mut modules| {
        let nevek = atalakit(&mut modules);
        if nevek.is_empty() {
            return Ok(nevek);
        }
        let ir = driver::compile_modules(&modules, fajl)?;
        driver::link(&ir, &dir.join("teszt.ll"), &exe, b)?;
        Ok(nevek)
    });
    let nevek = match forditas {
        Ok(n) => n,
        Err(e) => {
            println!("  HIBA  a fájl nem fordul le\n{}", behuz(&e));
            ossz.hibas += 1;
            return;
        }
    };
    if nevek.is_empty() {
        println!("  (nincs benne teszt)");
        return;
    }
    for (i, nev) in nevek.iter().enumerate() {
        if szuro.is_some_and(|s| !nev.contains(s)) {
            continue;
        }
        let out = match Command::new(&exe).arg(i.to_string()).output() {
            Ok(o) => o,
            Err(e) => {
                println!("  HIBA  {}\n        nem indítható a tesztprogram: {}", nev, e);
                ossz.hibas += 1;
                continue;
            }
        };
        let stdout = String::from_utf8_lossy(&out.stdout);
        let stderr = String::from_utf8_lossy(&out.stderr);
        if out.status.success() {
            println!("  ok    {}", nev);
            ossz.sikeres += 1;
            continue;
        }
        ossz.hibas += 1;
        println!("  HIBA  {}", nev);
        // a jelző előtt a teszt saját kimenete, utána az assert / hiba üzenete áll
        let (kimenet, uzenet) = match stdout.rfind(JELZO) {
            Some(p) => (&stdout[..p], stdout[p + JELZO.len()..].trim_start_matches('\n')),
            None => (&stdout[..], ""),
        };
        print!("{}", behuz(uzenet));
        if !stderr.trim().is_empty() {
            print!("{}", behuz(&stderr));
        }
        if uzenet.is_empty() && stderr.trim().is_empty() {
            match out.status.code() {
                Some(k) => println!("        a teszt {} kilépési kóddal leállt", k),
                None => println!("        a tesztet egy jelzés leállította"),
            }
        }
        if !kimenet.trim().is_empty() {
            println!("        --- a teszt kimenete ---\n{}", behuz(kimenet).trim_end());
        }
    }
}
