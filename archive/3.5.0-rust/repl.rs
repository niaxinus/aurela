//! Az interaktív parancsértelmező (`aurela` argumentum nélkül), a Python `>>>` módjának mintájára.
//!
//! Az Aurela fordított nyelv, ezért a parancsértelmező minden bevitelnél a munkamenet teljes
//! forrását fordítja le és futtatja: a `use` sorok és a definíciók (fn, record, enum, const …)
//! modulszinten, az utasítások egy `main` függvényben, a beírás sorrendjében. A kimenetből csak
//! az új utasításé látszik (a forrásba írt jelölő utáni rész). Egy kifejezés értékét kiírja.
//! Következmény: a korábbi utasítások mellékhatásai (fájlírás, külső program) minden futásnál
//! megismétlődnek – ezt a `.sugo` is jelzi.

use std::io::{BufRead, IsTerminal, Write};
use std::os::unix::process::CommandExt;
use std::path::PathBuf;
use std::process::{Command, Stdio};

use crate::driver;
use crate::sorszerk::{Sor, Sorszerk};

const JELOLO: &str = "\u{1}aurela-repl\u{1}";
const IO_ALNEV: &str = "__repl_io";
const ALAP_USE: &str = "use io (print)";

extern "C" {
    fn signal(jel: i32, kezelo: usize) -> usize;
}
const SIGINT: i32 = 2;

#[derive(Default)]
struct Munkamenet {
    hasznalat: Vec<String>,
    definiciok: Vec<(String, String)>, // (fajta + név, forrás)
    utasitasok: Vec<String>,
}

enum Fajta {
    Hasznalat,
    Definicio(String),
    Utasitas,
}

fn behuz(forras: &str, kitoltes: &str) -> String {
    forras.lines().map(|s| format!("{}{}\n", kitoltes, s)).collect()
}

impl Munkamenet {
    fn uj() -> Self {
        Munkamenet { hasznalat: vec![ALAP_USE.to_string()], ..Default::default() }
    }

    /// A teljes program forrása; `uj` az új utasítás (a jelölő után).
    fn forras(&self, uj: Option<&str>, jelolovel: bool) -> String {
        let mut s = String::new();
        for u in &self.hasznalat {
            s.push_str(u);
            s.push('\n');
        }
        if jelolovel {
            s.push_str(&format!("use io as {}\n", IO_ALNEV));
        }
        for (_, d) in &self.definiciok {
            s.push_str(d);
            s.push('\n');
        }
        s.push_str("fn main()\n");
        for u in &self.utasitasok {
            s.push_str(&behuz(u, "    "));
        }
        if jelolovel {
            s.push_str(&format!("    {}.kiir(\"\\x01aurela-repl\\x01\")\n", IO_ALNEV));
            s.push_str(&format!("    {}.hibat_ir(\"\\x01aurela-repl\\x01\")\n", IO_ALNEV));
        }
        if let Some(u) = uj {
            s.push_str(&behuz(u, "    "));
        }
        if self.utasitasok.is_empty() && uj.is_none() && !jelolovel {
            s.push_str("    return\n");
        }
        s
    }
}

fn fajta(bevitel: &str) -> Fajta {
    let elso = bevitel.trim_start();
    let szavak: Vec<&str> = elso.split_whitespace().take(4).collect();
    let szo = |i: usize| szavak.get(i).copied().unwrap_or("");
    if szo(0) == "use" {
        return Fajta::Hasznalat;
    }
    let nevbol = |s: &str| -> String {
        s.split(|c: char| !(c.is_alphanumeric() || c == '_')).next().unwrap_or("").to_string()
    };
    if szo(0).starts_with('@') {
        return Fajta::Definicio(format!("@ {}", bevitel.lines().nth(1).unwrap_or("")));
    }
    let i = if szo(0) == "pub" { 1 } else { 0 };
    match szo(i) {
        "fn" | "record" | "enum" | "const" => Fajta::Definicio(format!("{} {}", szo(i), nevbol(szo(i + 1)))),
        "async" if szo(i + 1) == "fn" => Fajta::Definicio(format!("fn {}", nevbol(szo(i + 2)))),
        "packed" => Fajta::Definicio(format!("record {}", nevbol(szo(i + 2)))),
        "init" if szavak.len() == 1 => Fajta::Definicio("init".into()),
        "test" if elso.contains('"') => Fajta::Definicio(format!("test {}", elso)),
        _ => Fajta::Utasitas,
    }
}

/// Kell-e további sort olvasni a bevitelhez (blokk fejsora)?
fn folytatando(elso: &str) -> bool {
    let t = elso.trim();
    let szo = t.split_whitespace().next().unwrap_or("");
    let kulcsszo = matches!(
        szo,
        "fn" | "async" | "pub" | "record" | "packed" | "enum" | "if" | "while" | "for" | "match"
            | "cond" | "init" | "test" | "else" | "elif" | "unsafe"
    );
    (kulcsszo && !t.starts_with("async(")) || szo.starts_with('@') || t.ends_with("=>")
}

fn zarojel_melyseg(s: &str) -> i32 {
    let mut m = 0;
    let mut szovegben = false;
    let mut vedett = false;
    for c in s.chars() {
        if szovegben {
            if vedett {
                vedett = false;
            } else if c == '\\' {
                vedett = true;
            } else if c == '"' {
                szovegben = false;
            }
        } else {
            match c {
                '"' => szovegben = true,
                '#' => break,
                '(' | '[' | '{' => m += 1,
                ')' | ']' | '}' => m -= 1,
                _ => {}
            }
        }
    }
    m
}

/// Egyetlen kifejezés-e (ekkor az értékét kiírjuk)? Az értékadás és az átirányítás nem.
fn kiirhato(bevitel: &str) -> bool {
    let t = bevitel.trim();
    if t.contains('\n') || t.contains(":=") {
        return false;
    }
    let atiranyitas = ["> \"", ">\"", "< \"", "<\"", ">> ", "2>"];
    if atiranyitas.iter().any(|a| t.contains(a)) {
        return false;
    }
    let elso = t.split_whitespace().next().unwrap_or("");
    !matches!(elso, "return" | "break" | "continue" | "assert")
}

struct Futas {
    kod: i32,
    kimenet: String,
    hibakimenet: String,
}

struct Ertelmezo {
    mm: Munkamenet,
    dir: PathBuf,
    beallitas: driver::Beallitas,
}

impl Ertelmezo {
    fn fordit(&self, forras: &str) -> Result<String, String> {
        let f = self.dir.join("repl.aur");
        std::fs::write(&f, forras).map_err(|e| format!("nem írható: {}: {}", f.display(), e))?;
        driver::compile_to_ir(&f).map_err(|e| e.replace(&f.display().to_string(), "repl"))
    }

    fn futtat(&self, ir: &str) -> Result<Futas, String> {
        let exe = self.dir.join("program");
        driver::link(ir, &self.dir.join("program.ll"), &exe, &self.beallitas)?;
        let mut cmd = Command::new(&exe);
        cmd.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
        // a Ctrl+C csak a programot állítsa le, a parancsértelmezőt ne
        unsafe {
            cmd.pre_exec(|| {
                signal(SIGINT, 0);
                Ok(())
            });
            signal(SIGINT, 1);
        }
        let ki = cmd.output();
        unsafe {
            signal(SIGINT, 0);
        }
        let ki = ki.map_err(|e| format!("nem indítható a program: {}", e))?;
        Ok(Futas {
            kod: ki.status.code().unwrap_or(130),
            kimenet: String::from_utf8_lossy(&ki.stdout).into_owned(),
            hibakimenet: String::from_utf8_lossy(&ki.stderr).into_owned(),
        })
    }

    /// Egy bevitel feldolgozása; a kimenetet kiírja.
    fn bevisz(&mut self, bevitel: &str) {
        match fajta(bevitel) {
            Fajta::Hasznalat => {
                // a saját `use io …` felváltja az alapértelmezett `use io (print)`-et
                if bevitel.trim() == "use io" && self.mm.hasznalat.iter().any(|u| u == ALAP_USE) {
                    return; // az `io.` az alapértelmezett sorral is elérhető
                }
                let sajat_io = bevitel.split_whitespace().nth(1) == Some("io");
                let alap = if sajat_io { self.mm.hasznalat.iter().position(|u| u == ALAP_USE) } else { None };
                if let Some(i) = alap {
                    self.mm.hasznalat.remove(i);
                }
                self.mm.hasznalat.push(bevitel.trim().to_string());
                if let Err(e) = self.fordit(&self.mm.forras(None, false)) {
                    self.mm.hasznalat.pop();
                    if alap.is_some() {
                        self.mm.hasznalat.insert(0, ALAP_USE.to_string());
                    }
                    eprintln!("{}", e);
                }
            }
            Fajta::Definicio(kulcs) => {
                let regi = self.mm.definiciok.iter().position(|(k, _)| *k == kulcs);
                let elozo = regi.map(|i| self.mm.definiciok[i].1.clone());
                match regi {
                    Some(i) => self.mm.definiciok[i].1 = bevitel.to_string(),
                    None => self.mm.definiciok.push((kulcs, bevitel.to_string())),
                }
                // a definíció nem fut, csak a fordítás ellenőrzi (a korábbi utasításokkal együtt)
                if let Err(e) = self.fordit(&self.mm.forras(None, false)) {
                    match (regi, elozo) {
                        (Some(i), Some(d)) => self.mm.definiciok[i].1 = d,
                        _ => {
                            self.mm.definiciok.pop();
                        }
                    }
                    eprintln!("{}", e);
                }
            }
            Fajta::Utasitas => self.utasitas(bevitel),
        }
    }

    fn utasitas(&mut self, bevitel: &str) {
        // előbb kifejezésként (az értékét kiírva), ha nem fordul, utasításként
        let mut ir = None;
        if kiirhato(bevitel) {
            let kiiro = format!("{}.print({})", IO_ALNEV, bevitel.trim());
            ir = self.fordit(&self.mm.forras(Some(&kiiro), true)).ok();
        }
        let ir = match ir {
            Some(ir) => ir,
            None => match self.fordit(&self.mm.forras(Some(bevitel), true)) {
                Ok(ir) => ir,
                Err(e) => {
                    eprintln!("{}", e);
                    return;
                }
            },
        };
        let f = match self.futtat(&ir) {
            Ok(f) => f,
            Err(e) => {
                eprintln!("{}", e);
                return;
            }
        };
        let uj = |s: &str| -> String {
            match s.find(JELOLO) {
                Some(i) => {
                    let utana = &s[i + JELOLO.len()..];
                    utana.strip_prefix('\n').unwrap_or(utana).to_string()
                }
                None => s.to_string(), // a korábbi utasítások hibáztak (pl. változott a környezet)
            }
        };
        print!("{}", uj(&f.kimenet));
        let _ = std::io::stdout().flush();
        eprint!("{}", uj(&f.hibakimenet));
        if f.kod == 0 {
            self.mm.utasitasok.push(bevitel.to_string());
        } else if f.kod == 130 {
            eprintln!("megszakítva (az utasítás nem került a munkamenetbe)");
        } else {
            eprintln!("(kilépési kód: {}; az utasítás nem került a munkamenetbe)", f.kod);
        }
    }

    /// Ponttal kezdődő parancs; `false`, ha ki kell lépni.
    fn parancs(&mut self, sor: &str) -> bool {
        let mut it = sor.split_whitespace();
        let p = it.next().unwrap_or("");
        let arg = it.next();
        match p {
            ".kilep" | ".exit" | ".q" => return false,
            ".sugo" | ".help" => print!("{}", SUGO),
            ".forras" => print!("{}", self.mm.forras(None, false)),
            ".torol" => {
                self.mm = Munkamenet::uj();
                println!("a munkamenet üres");
            }
            ".vissza" => {
                if self.mm.utasitasok.pop().is_some() {
                    println!("az utolsó utasítás törölve");
                } else {
                    println!("nincs utasítás");
                }
            }
            ".ment" => match arg {
                Some(f) => match std::fs::write(f, self.mm.forras(None, false)) {
                    Ok(()) => println!("mentve: {}", f),
                    Err(e) => eprintln!("nem írható: {}: {}", f, e),
                },
                None => eprintln!("használat: .ment <fájl.aur>"),
            },
            ".betolt" => match arg {
                Some(f) => match std::fs::read_to_string(f) {
                    Ok(s) => self.betolt(&s),
                    Err(e) => eprintln!("nem olvasható: {}: {}", f, e),
                },
                None => eprintln!("használat: .betolt <fájl.aur>"),
            },
            _ => eprintln!("ismeretlen parancs: {} (.sugo)", p),
        }
        true
    }

    /// Egy fájl modulszintű elemeinek felvétele; a `main` törzse utasításként kerül be.
    fn betolt(&mut self, s: &str) {
        let mut darab: Vec<String> = Vec::new();
        for sor in s.lines() {
            let t = sor.trim();
            if t.is_empty() || (t.starts_with('#') && !sor.starts_with(' ')) {
                continue;
            }
            if sor.starts_with(' ') && !darab.is_empty() {
                let d = darab.last_mut().unwrap();
                d.push('\n');
                d.push_str(sor);
            } else {
                darab.push(sor.to_string());
            }
        }
        for d in darab {
            if d.trim_start().starts_with("module ") {
                continue;
            }
            if d.starts_with("fn main()") {
                let torzs: Vec<&str> = d.lines().skip(1).collect();
                let szint = torzs.iter().map(|s| s.len() - s.trim_start().len()).min().unwrap_or(0);
                let torzs: String = torzs.iter().map(|s| format!("{}\n", &s[szint.min(s.len())..])).collect();
                if !torzs.trim().is_empty() {
                    self.mm.utasitasok.push(torzs.trim_end().to_string());
                }
                continue;
            }
            match fajta(&d) {
                Fajta::Hasznalat => {
                    if d.split_whitespace().nth(1) == Some("io") {
                        self.mm.hasznalat.retain(|u| u != ALAP_USE);
                    }
                    if !self.mm.hasznalat.contains(&d) {
                        self.mm.hasznalat.push(d);
                    }
                }
                Fajta::Definicio(k) => self.mm.definiciok.push((k, d)),
                Fajta::Utasitas => self.mm.utasitasok.push(d),
            }
        }
        match self.fordit(&self.mm.forras(None, false)) {
            Ok(_) => println!("betöltve"),
            Err(e) => eprintln!("{}\n(a betöltött forrás nem fordul; .torol vagy .vissza)", e),
        }
    }
}

const SUGO: &str = "\
Aurela interaktív mód. Írj utasítást, kifejezést (az értéke kiíródik) vagy definíciót
(fn, record, enum, const, use). A blokkot (fn, if, for, while, match …) üres sor zárja.
A print alapból elérhető (use io (print)).
Parancsok:
  .sugo            ez a súgó
  .forras          a munkamenet forrása (mint egy .aur fájl)
  .ment <f.aur>    a munkamenet mentése fájlba
  .betolt <f.aur>  egy fájl definícióinak (és a main törzsének) felvétele
  .vissza          az utolsó utasítás törlése
  .torol           mindent töröl
  .kilep           kilépés (vagy Ctrl+D)
Megjegyzés: minden bevitelnél az egész munkamenet újrafordul és lefut, így a korábbi
utasítások mellékhatásai (fájlírás, külső program) megismétlődnek; a kimenetükből csak
az újé látszik. Azonos nevű fn / record / enum / const újradefiniálása felülírja a régit.
A Ctrl+C futás közben a programot állítja le, szerkesztés közben eldobja a bevitelt.
A modulokat (use) az aktuális könyvtárban is keresi.
Szerkesztés: nyilak (fel / le: előzmények, ~/.aurela_elozmeny), Home / End, Del, Tab (4 szóköz),
Ctrl+A / E / K / U / W / L, Ctrl+balra / jobbra: szavanként. A blokkban a behúzás magától kitöltődik.
";

/// Az interaktív mód; ha a bemenet nem terminál (cső), prompt és fejléc nélkül fut.
pub fn futtat(verzio: &str) -> Result<i32, String> {
    let interaktiv = std::io::stdin().is_terminal();
    // a munkakönyvtár moduljai is elérhetők legyenek
    let cwd = std::env::current_dir().map_err(|e| e.to_string())?;
    let ut = match std::env::var("AURELA_UT") {
        Ok(u) if !u.is_empty() => format!("{}:{}", cwd.display(), u),
        _ => cwd.display().to_string(),
    };
    std::env::set_var("AURELA_UT", ut);
    let dir = std::env::temp_dir().join(format!("aurela-repl-{}", std::process::id()));
    std::fs::create_dir_all(&dir).map_err(|e| format!("nem hozható létre: {}: {}", dir.display(), e))?;
    let mut beallitas = driver::Beallitas::default();
    // a gyors fordítás fontosabb a leggyorsabb kódnál
    if std::env::var("AURELA_PROFIL").is_err() {
        beallitas.profil = driver::Profil::Safe;
    }
    let mut e = Ertelmezo { mm: Munkamenet::uj(), dir: dir.clone(), beallitas };
    if interaktiv {
        println!("Aurela {} – interaktív mód. Súgó: .sugo, kilépés: .kilep vagy Ctrl+D", verzio);
    }
    let stdin = std::io::stdin();
    // a stdin zárját csak csőből olvasva fogjuk (a sorszerkesztő közvetlenül olvas)
    let mut sorok = (!interaktiv).then(|| stdin.lock().lines());
    let mut szerk = Sorszerk::uj();
    // None: a bemenet vége; Some(None): Ctrl+C (a bevitel eldobása)
    let mut beolvas = |prompt: &str, elotolt: &str| -> Option<Option<String>> {
        if let Some(sorok) = sorok.as_mut() {
            return sorok.next().and_then(|r| r.ok()).map(Some);
        }
        match szerk.olvas(prompt, elotolt) {
            Sor::Kesz(s) => Some(Some(s)),
            Sor::Megszakitva => Some(None),
            Sor::Vege => None,
        }
    };
    loop {
        let Some(elso) = beolvas("aurela> ", "") else { break };
        let Some(elso) = elso else { continue };
        let t = elso.trim();
        if t.is_empty() || t.starts_with('#') {
            continue;
        }
        if t.starts_with('.') {
            if !e.parancs(t) {
                break;
            }
            continue;
        }
        if t == "exit" || t == "kilep" || t == "exit()" {
            break;
        }
        let mut bevitel = elso.trim_end().to_string();
        let blokk = folytatando(&elso);
        let mut melyseg = zarojel_melyseg(&elso);
        let mut vege = false;
        let mut eldobva = false;
        let mut elozo = elso.clone();
        while blokk || melyseg > 0 {
            // a következő sor behúzása: mint az előzőé, blokk fejsora után 4-gyel több
            let mut behuzas = " ".repeat(elozo.len() - elozo.trim_start().len());
            if blokk && folytatando(&elozo) {
                behuzas.push_str("    ");
            }
            if !blokk {
                behuzas.clear();
            }
            let Some(sor) = beolvas("   ...> ", &behuzas) else {
                vege = true;
                break;
            };
            let Some(sor) = sor else {
                eldobva = true;
                break;
            };
            elozo = sor.clone();
            if sor.trim().is_empty() && melyseg <= 0 {
                break;
            }
            melyseg += zarojel_melyseg(&sor);
            bevitel.push('\n');
            bevitel.push_str(sor.trim_end());
            if !blokk && melyseg <= 0 {
                break;
            }
        }
        if eldobva {
            continue;
        }
        // az első sor behúzása ne számítson
        let szint = bevitel.len() - bevitel.trim_start().len();
        let bevitel: String = bevitel
            .lines()
            .map(|s| if s.len() >= szint && s[..szint].trim().is_empty() { &s[szint..] } else { s })
            .collect::<Vec<_>>()
            .join("\n");
        e.bevisz(&bevitel);
        if vege {
            break;
        }
    }
    if interaktiv {
        println!();
    }
    let _ = std::fs::remove_dir_all(&dir);
    Ok(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fajtak() {
        assert!(matches!(fajta("use matek"), Fajta::Hasznalat));
        assert!(matches!(fajta("fn f(x: int) -> int\n    return x"), Fajta::Definicio(k) if k == "fn f"));
        assert!(matches!(fajta("pub async fn g()"), Fajta::Definicio(k) if k == "fn g"));
        assert!(matches!(fajta("record Pont"), Fajta::Definicio(k) if k == "record Pont"));
        assert!(matches!(fajta("x := 5"), Fajta::Utasitas));
        assert!(matches!(fajta("print(1)"), Fajta::Utasitas));
    }

    #[test]
    fn folytatas_es_kiiras() {
        assert!(folytatando("for i in 0..3"));
        assert!(!folytatando("x := async(f, 1)"));
        assert!(!folytatando("print(1)"));
        assert_eq!(zarojel_melyseg("f(1, [2,"), 2);
        assert_eq!(zarojel_melyseg("print(\")\\\"\")"), 0);
        assert!(kiirhato("1 + 2"));
        assert!(!kiirhato("x := 1"));
        assert!(!kiirhato("f() > \"ki.txt\""));
    }
}
