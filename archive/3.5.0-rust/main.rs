mod ast;
mod bitops;
mod codegen;
mod driver;
mod error;
mod bpf;
mod doksi;
mod formazo;
mod fuggoseg;
mod lsp;
mod gpu;
mod kepesseg;
mod lexer;
mod loader;
mod mer;
mod parser;
mod parhuzamos;
mod repl;
mod sorszerk;
mod tast;
mod teszt;
mod token;
mod typeck;

use std::io::{IsTerminal, Write};
use std::path::{Path, PathBuf};
use std::process::{exit, Command, Stdio};

const VERSION: &str = env!("CARGO_PKG_VERSION");

/// A nyelvi leírás, a fordítóba ágyazva (`aurela doksi`).
const DOCS: &str = include_str!("../docs/nyelv.md");
const BEVEZETO: &str = include_str!("../docs/bevezeto.md");

fn usage() -> String {
    format!(
        "\
Aurela fordító v{VERSION}

Használat:
  aurela                                                interaktív mód (mint a python; súgó: .sugo)
  aurela build <fájl.aur> [-o <kimenet>] [--emit-ll] [kapcsolók]   natív bináris készítése
  aurela build --cel bpf <fájl.aur> [-o <x.bpf.o>]     csak a BPF-programok objektuma (ELF, vizsgálathoz)
  aurela build --cel onallo <fájl.aur> [-o <ki>]       KÍSÉRLETI: libc nélküli statikus bináris (csak a mag és az io.print)
  aurela run [kapcsolók] <fájl.aur> [argumentumok...]   fordítás és azonnali futtatás
  aurela teszt [fájl.aur | könyvtár]... [--szuro <szöveg>] [kapcsolók]   a tesztblokkok (test) futtatása
  aurela mer [fájl.aur | könyvtár]... [--ismetles N] [--ment <fájl>] [--osszevet <fájl>]
             [--fordito <aurela>] [--cpp] [kapcsolók]    futási idők mérése és összevetése
                                                       (--cpp: a cpp/<név>.cpp párral, clang++ -O3)
  aurela ir <fájl.aur>                                 a generált LLVM IR kiírása
  aurela uj <projekt>                                  új Aurela-projekt létrehozása
  aurela bevezeto                                      bevezető: egy óra alatt egy tesztelt programig
  aurela doksi                                         a nyelvi leírás megjelenítése
  aurela doksi <fájl | könyvtár>... [-o <ki.md>]      a modulok nyilvános felülete Markdownban
  aurela fmt [fájl | könyvtár]... [--ellenoriz]       formázás (--ellenoriz: csak jelzi, mi változna)
  aurela frissit [könyvtár]                           az aurela.toml git-függőségeinek újrafeloldása (aurela.lock)
  aurela lsp                                           nyelvi szerver (LSP) a szerkesztőknek, stdio-n
  aurela --verzio                                      a fordító verziója és a natív háttér

Fordítási kapcsolók (build / run):
  --profil <p>     safe | max (alap) | fast | size | debug  (az nxcc profiljai; fast = -ffast-math:
                   FMA és átrendezés, a lebegőpontos eredmény eltérhet, NaN / végtelen nem várható)
  --hordozhato     általános x86-64 szint a pontos CPU helyett (más gépen is fut)
  --vedett[=max]   visszafejtés elleni védelem (szimbólumok eltávolítása stb.)
  --statikus       statikus, musl libc-vel szerkesztett bináris: megosztott könyvtár nélkül fut
                   (initramfs, rendszerprogramok); musl-clang vagy musl-gcc kell hozzá

A natív kódot az nxcc készíti, ha telepítve van; különben clang, az nxcc mintájára
összeállított flag-ekkel.

Környezeti változók: AURELA_CC (natív fordító: nxcc vagy clang), AURELA_PROFIL (alapprofil),
AURELA_STATIKUS_CC (a --statikus fordítója, ha nem a musl-clang / musl-gcc),
AURELA_SZALAK (szálak száma), AURELA_GPU=0 (GPU kikapcsolása), AURELA_DEBUG_ARC=1 (szivárgásszámláló)
"
    )
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let code = match run_cli(&args) {
        Ok(code) => code,
        Err(msg) => {
            eprintln!("{}", msg);
            1
        }
    };
    exit(code);
}

fn run_cli(args: &[String]) -> Result<i32, String> {
    let (cmd, rest) = match args.split_first() {
        Some((c, r)) => (c.as_str(), r),
        None => return repl::futtat(VERSION),
    };
    match cmd {
        "build" => build(rest),
        "run" => run(rest),
        "teszt" => test(rest),
        "mer" => measure(rest),
        "ir" => {
            let input = single_input(rest)?;
            print!("{}", driver::compile_to_ir(&input)?);
            Ok(0)
        }
        "uj" => new_project(rest),
        "doksi" if rest.is_empty() => show_docs(DOCS),
        "bevezeto" => show_docs(BEVEZETO),
        "doksi" => api_doksi(rest),
        "fmt" => fmt(rest),
        "frissit" => frissit(rest),
        "lsp" => Ok(lsp::futtat()),
        "-V" | "--verzio" | "--version" | "verzio" => {
            println!("aurela {}", VERSION);
            println!("natív háttér: {}", driver::Hatter::detect().describe());
            Ok(0)
        }
        "-h" | "--help" | "help" | "sugo" => {
            print!("{}", usage());
            Ok(0)
        }
        other => Err(format!("ismeretlen parancs: '{}'\n\n{}", other, usage())),
    }
}

/// Az .aur fájlok a megadott utakon (könyvtárban rekurzívan, rendezve).
fn aur_fajlok(utak: &[PathBuf]) -> Vec<PathBuf> {
    fn bejar(p: &std::path::Path, ki: &mut Vec<PathBuf>) {
        if p.is_dir() {
            let mut elemek: Vec<PathBuf> = std::fs::read_dir(p)
                .map(|r| r.filter_map(|e| e.ok().map(|e| e.path())).collect())
                .unwrap_or_default();
            elemek.sort();
            for e in elemek {
                bejar(&e, ki);
            }
        } else if p.extension().is_some_and(|x| x == "aur") {
            ki.push(p.to_path_buf());
        }
    }
    let mut ki = Vec::new();
    for u in utak {
        bejar(u, &mut ki);
    }
    ki
}

/// `aurela doksi <utak> [-o ki.md]`: a modulok nyilvános felülete (a nyilvános elem nélküli
/// modulok – pl. a programok main-je – kimaradnak, ha könyvtárat kap)
fn api_doksi(args: &[String]) -> Result<i32, String> {
    let mut utak = Vec::new();
    let mut kimenet: Option<PathBuf> = None;
    let mut it = args.iter();
    while let Some(a) = it.next() {
        match a.as_str() {
            "-o" => kimenet = Some(PathBuf::from(it.next().ok_or("a '-o' után add meg a kimeneti fájlt")?)),
            s if s.starts_with('-') => return Err(format!("ismeretlen kapcsoló: '{}'", s)),
            s => utak.push(PathBuf::from(s)),
        }
    }
    let egy_fajl = utak.len() == 1 && utak[0].is_file();
    let mut md = String::from("# Modulok\n\n");
    for f in aur_fajlok(&utak) {
        let resz = doksi::modul(&f)?;
        if !egy_fajl && resz.contains("(nincs nyilvános eleme)") {
            continue;
        }
        md.push_str(&resz);
    }
    match kimenet {
        Some(k) => std::fs::write(&k, md).map_err(|e| format!("nem írható: {}: {}", k.display(), e))?,
        None => print!("{}", md),
    }
    Ok(0)
}

/// `aurela fmt [utak] [--ellenoriz]`
/// `aurela frissit [könyvtár]`: a git-függőségek újrafeloldása és az aurela.lock újraírása.
fn frissit(args: &[String]) -> Result<i32, String> {
    let dir = match args {
        [] => std::path::PathBuf::from("."),
        [d] => {
            let p = std::path::PathBuf::from(d);
            if p.is_file() { p.parent().map(|x| x.to_path_buf()).unwrap_or_default() } else { p }
        }
        _ => return Err("használat: aurela frissit [könyvtár]".into()),
    };
    let utak = fuggoseg::keresesi_utak(&dir, true)?;
    if utak.is_empty() {
        println!("nincs aurela.toml (vagy nincs benne út és függőség)");
    } else {
        for u in utak {
            println!("{}", u.display());
        }
    }
    Ok(0)
}

fn fmt(args: &[String]) -> Result<i32, String> {
    let mut ellenoriz = false;
    let mut utak = Vec::new();
    for a in args {
        match a.as_str() {
            "--ellenoriz" => ellenoriz = true,
            s if s.starts_with('-') => return Err(format!("ismeretlen kapcsoló: '{}'", s)),
            s => utak.push(PathBuf::from(s)),
        }
    }
    if utak.is_empty() {
        utak.push(PathBuf::from("."));
    }
    let (mut valtozna, mut hibas, mut db) = (0, 0, 0);
    for f in aur_fajlok(&utak) {
        db += 1;
        let src = std::fs::read_to_string(&f).map_err(|e| format!("nem olvasható: {}: {}", f.display(), e))?;
        match formazo::formaz(&src) {
            Ok(uj) if uj == src => {}
            Ok(uj) => {
                valtozna += 1;
                if ellenoriz {
                    println!("{}: nincs formázva", f.display());
                } else {
                    std::fs::write(&f, uj).map_err(|e| format!("nem írható: {}: {}", f.display(), e))?;
                    println!("{}: formázva", f.display());
                }
            }
            Err(e) => {
                hibas += 1;
                eprintln!("{}: {}", f.display(), e);
            }
        }
    }
    let ige = if ellenoriz { "formázandó" } else { "formázva" };
    eprintln!("{} fájl: {} {}, {} hibás", db, valtozna, ige, hibas);
    Ok(if hibas > 0 || (ellenoriz && valtozna > 0) { 1 } else { 0 })
}

fn single_input(args: &[String]) -> Result<PathBuf, String> {
    match args {
        [one] => Ok(PathBuf::from(one)),
        _ => Err(format!("pontosan egy forrásfájlt adj meg\n\n{}", usage())),
    }
}

fn build(args: &[String]) -> Result<i32, String> {
    let mut input: Option<PathBuf> = None;
    let mut output: Option<PathBuf> = None;
    let mut emit_ll = false;
    let mut bpf_cel = false;
    let mut onallo = false;
    let mut beallitas = driver::Beallitas::default();
    let mut it = args.iter();
    while let Some(a) = it.next() {
        if compile_option(a, &mut it, &mut beallitas)? {
            continue;
        }
        match a.as_str() {
            "-o" => {
                let v = it.next().ok_or("a '-o' után add meg a kimeneti fájlt")?;
                output = Some(PathBuf::from(v));
            }
            "--emit-ll" => emit_ll = true,
            "--cel" => match it.next().map(String::as_str) {
                Some("bpf") => bpf_cel = true,
                Some("natív" | "nativ") => bpf_cel = false,
                Some("onallo" | "önálló") => onallo = true,
                _ => return Err("a '--cel' után: bpf, nativ vagy onallo".into()),
            },
            s if s.starts_with('-') => return Err(format!("ismeretlen kapcsoló: '{}'", s)),
            s => {
                if input.replace(PathBuf::from(s)).is_some() {
                    return Err("csak egy forrásfájl adható meg".into());
                }
            }
        }
    }
    let input = input.ok_or_else(|| format!("hiányzik a forrásfájl\n\n{}", usage()))?;
    if bpf_cel {
        let output = output.unwrap_or_else(|| input.with_extension("bpf.o"));
        let (obj, ir) = driver::compile_bpf_objektum(&input)?;
        std::fs::write(&output, obj).map_err(|e| format!("nem írható: {}: {}", output.display(), e))?;
        if emit_ll {
            let ll = output.with_extension("ll");
            std::fs::write(&ll, ir).map_err(|e| format!("nem írható: {}: {}", ll.display(), e))?;
        }
        return Ok(0);
    }
    let output = output.unwrap_or_else(|| default_output(&input));

    let ir = driver::compile_to_ir(&input)?;
    if onallo {
        let ll = if emit_ll { output.with_extension("ll") } else { driver::temp_dir()?.join("program.ll") };
        let r = driver::link_onallo(&ir, &ll, &output);
        if !emit_ll {
            let _ = std::fs::remove_dir_all(ll.parent().unwrap());
        }
        r?;
        return Ok(0);
    }
    if emit_ll {
        // kérésre az LLVM IR a kimenet mellé kerül
        driver::link(&ir, &output.with_extension("ll"), &output, &beallitas)?;
    } else {
        // a köztes fájlok az ideiglenes könyvtárba kerülnek
        let dir = driver::temp_dir()?;
        let result = driver::link(&ir, &dir.join("program.ll"), &output, &beallitas);
        let _ = std::fs::remove_dir_all(&dir);
        result?;
    }
    Ok(0)
}

/// `aurela run <fájl.aur> [argumentumok...]` – az argumentumok a programé.
fn run(args: &[String]) -> Result<i32, String> {
    // a forrásfájl előtti kapcsolók a fordítóé, utána minden a programé
    let mut beallitas = driver::Beallitas::default();
    let mut it = args.iter();
    let input = loop {
        let Some(a) = it.next() else {
            return Err(format!("hiányzik a forrásfájl\n\n{}", usage()));
        };
        if compile_option(a, &mut it, &mut beallitas)? {
            continue;
        }
        if a.starts_with('-') {
            return Err(format!("ismeretlen kapcsoló: '{}'", a));
        }
        break PathBuf::from(a);
    };
    let prog_args: Vec<&String> = it.collect();
    let ir = driver::compile_to_ir(&input)?;
    let dir = driver::temp_dir()?;
    let exe = dir.join("program");
    let result = driver::link(&ir, &dir.join("program.ll"), &exe, &beallitas).and_then(|_| {
        Command::new(&exe)
            .args(prog_args)
            .status()
            .map_err(|e| format!("nem indítható a program: {}", e))
    });
    let _ = std::fs::remove_dir_all(&dir);
    Ok(result?.code().unwrap_or(1))
}

/// `aurela teszt [célok...]` – a `test "név"` blokkok futtatása; cél nélkül az aktuális könyvtárban.
fn test(args: &[String]) -> Result<i32, String> {
    let mut beallitas = driver::Beallitas::default();
    // a teszteknél a gyors fordítás fontosabb a leggyorsabb kódnál
    if std::env::var("AURELA_PROFIL").is_err() {
        beallitas.profil = driver::Profil::Safe;
    }
    let mut celok: Vec<PathBuf> = Vec::new();
    let mut szuro: Option<String> = None;
    let mut it = args.iter();
    while let Some(a) = it.next() {
        if compile_option(a, &mut it, &mut beallitas)? {
            continue;
        }
        match a.as_str() {
            "--szuro" => {
                let v = it.next().ok_or("a '--szuro' után add meg a tesztnév részletét")?;
                szuro = Some(v.clone());
            }
            s if s.starts_with('-') => return Err(format!("ismeretlen kapcsoló: '{}'", s)),
            s => celok.push(PathBuf::from(s)),
        }
    }
    if celok.is_empty() {
        celok.push(PathBuf::from("."));
    }
    let eredmeny = teszt::futtat(&celok, szuro.as_deref(), &beallitas)?;
    Ok(if eredmeny.hibas == 0 { 0 } else { 1 })
}

/// `aurela mer [célok...]` – mérőkészlet; cél nélkül a `meres` könyvtár programjai.
fn measure(args: &[String]) -> Result<i32, String> {
    let mut beallitas = driver::Beallitas::default();
    let mut p = mer::Parameterek {
        celok: Vec::new(),
        ismetles: 5,
        ment: None,
        osszevet: None,
        fordito: None,
        kapcsolok: Vec::new(),
        cpp: false,
    };
    let mut it = args.iter();
    while let Some(a) = it.next() {
        let elotte = it.len();
        if compile_option(a, &mut it, &mut beallitas)? {
            // a másik fordítónak (--fordito) ugyanezek a kapcsolók mennek tovább
            p.kapcsolok.push(a.clone());
            if it.len() < elotte {
                p.kapcsolok.push(args[args.len() - it.len() - 1].clone());
            }
            continue;
        }
        let mut ertek = |mi: &str| it.next().cloned().ok_or(format!("a '{}' után hiányzik az érték", mi));
        match a.as_str() {
            "--ismetles" => {
                p.ismetles = ertek("--ismetles")?
                    .parse()
                    .ok()
                    .filter(|n| *n >= 1)
                    .ok_or("az '--ismetles' értéke pozitív egész legyen")?;
            }
            "--ment" => p.ment = Some(PathBuf::from(ertek("--ment")?)),
            "--osszevet" => p.osszevet = Some(PathBuf::from(ertek("--osszevet")?)),
            "--fordito" => p.fordito = Some(ertek("--fordito")?),
            "--cpp" => p.cpp = true,
            s if s.starts_with('-') => return Err(format!("ismeretlen kapcsoló: '{}'", s)),
            s => p.celok.push(PathBuf::from(s)),
        }
    }
    if p.celok.is_empty() {
        p.celok.push(PathBuf::from("meres"));
    }
    mer::futtat(&p, &beallitas)?;
    Ok(0)
}

/// `aurela uj <projekt>` – új projektkönyvtár egy működő main.aur-ral.
fn new_project(args: &[String]) -> Result<i32, String> {
    let [name] = args else {
        return Err("használat: aurela uj <projekt>".into());
    };
    let dir = PathBuf::from(name);
    if dir.exists() && std::fs::read_dir(&dir).map(|mut d| d.next().is_some()).unwrap_or(true) {
        return Err(format!("a(z) '{}' már létezik és nem üres", dir.display()));
    }
    let bin = dir.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_else(|| "program".into());
    let main_aur = "\
module main
use io (print)

# A köszöntés szövege.
fn koszontes(nev: string) -> string
    return \"Szia, \" + nev + \"!\"

fn main()
    args := io.argumentumok()
    nev := \"világ\"
    if len(args) > 0
        nev = args[0]
    print(koszontes(nev))

test \"köszöntés\"
    assert koszontes(\"Aurela\") == \"Szia, Aurela!\"
";
    let readme = format!(
        "# {bin}\n\nAurela-projekt.\n\n```\naurela run main.aur            # fordítás és futtatás\naurela teszt main.aur          # a test blokkok futtatása\naurela build main.aur -o {bin}  # natív bináris\n./{bin}\n```\n\nBevezető: `aurela bevezeto`; nyelvi leírás: `aurela doksi`\n"
    );
    let write = |file: &str, content: &str| {
        std::fs::write(dir.join(file), content).map_err(|e| format!("nem írható: {}: {}", dir.join(file).display(), e))
    };
    std::fs::create_dir_all(&dir).map_err(|e| format!("nem hozható létre: {}: {}", dir.display(), e))?;
    write("main.aur", main_aur)?;
    write("README.md", &readme)?;
    write(".gitignore", &format!("/{bin}\n*.ll\n"))?;
    println!("Létrehozva: {}/", dir.display());
    println!("  cd {}\n  aurela run main.aur", dir.display());
    Ok(0)
}

/// `aurela doksi` – a nyelvi leírás; terminálban lapozóval (less), egyébként a kimenetre.
fn show_docs(szoveg: &str) -> Result<i32, String> {
    if std::io::stdout().is_terminal() {
        if let Ok(mut pager) = Command::new("less").arg("-R").stdin(Stdio::piped()).spawn() {
            if let Some(stdin) = pager.stdin.as_mut() {
                let _ = stdin.write_all(szoveg.as_bytes());
            }
            drop(pager.stdin.take());
            let _ = pager.wait();
            return Ok(0);
        }
    }
    print!("{}", szoveg);
    Ok(0)
}

/// A build és run közös fordítási kapcsolói. `true`, ha az `a` ilyen kapcsoló volt.
fn compile_option<'a>(
    a: &str,
    it: &mut impl Iterator<Item = &'a String>,
    b: &mut driver::Beallitas,
) -> Result<bool, String> {
    if let Some(p) = a.strip_prefix("--profil=") {
        b.profil = driver::Profil::parse(p)?;
    } else if a == "--profil" {
        let p = it.next().ok_or("a '--profil' után add meg a profilt (safe, max, fast, size, debug)")?;
        b.profil = driver::Profil::parse(p)?;
    } else if a == "--hordozhato" {
        b.hordozhato = true;
    } else if a == "--statikus" {
        b.statikus = true;
    } else if a == "--vedett" {
        b.vedett = Some("on".into());
    } else if let Some(l) = a.strip_prefix("--vedett=") {
        match l {
            "on" | "max" => b.vedett = Some(l.into()),
            _ => return Err(format!("ismeretlen védelmi szint: '{}' (lehet: on, max)", l)),
        }
    } else {
        return Ok(false);
    }
    Ok(true)
}

fn default_output(input: &Path) -> PathBuf {
    let stem = input.file_stem().map(|s| s.to_os_string()).unwrap_or_else(|| "a.out".into());
    PathBuf::from(stem)
}
