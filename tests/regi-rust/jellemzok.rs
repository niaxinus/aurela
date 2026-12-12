//! Jellemzőnkénti fordítótesztek.
//!
//! - `tests/jellemzok/*.aur`: `test "név"` blokkok, az `aurela teszt` futtatja őket;
//! - `tests/hibak/*.aur`: az első sor a várt hibaüzenet:
//!   `# hiba: <sor>:<oszlop>: <üzenet>` (fordítási hiba) vagy `# futás: <üzenet>` (futásidejű hiba);
//! - a tesztelő saját viselkedése (sikertelen teszt jelentése, szűrés, kilépési kód).

use std::path::{Path, PathBuf};
use std::process::{Command, Output};

fn aurela(args: &[&str]) -> Output {
    Command::new(env!("CARGO_BIN_EXE_aurela")).args(args).output().expect("nem indítható az aurela")
}

fn szoveg(b: &[u8]) -> String {
    String::from_utf8_lossy(b).into_owned()
}

#[test]
fn jellemzok() {
    let out = aurela(&["teszt", "tests/jellemzok"]);
    let stdout = szoveg(&out.stdout);
    assert!(out.status.success(), "{}\n{}", stdout, szoveg(&out.stderr));
    assert!(stdout.contains("0 hibás"), "{}", stdout);
    // minden fájl sorra került (a segédmodulokban nincs teszt)
    let fajlok = std::fs::read_dir("tests/jellemzok")
        .unwrap()
        .filter_map(|e| e.ok())
        .filter(|e| e.path().extension().is_some_and(|x| x == "aur"))
        .count();
    let futott = stdout.lines().filter(|l| l.starts_with("tests/jellemzok/")).count();
    assert_eq!(fajlok, futott, "{}", stdout);
}

#[test]
fn hibauzenetek() {
    let mut fajlok: Vec<PathBuf> = std::fs::read_dir("tests/hibak")
        .unwrap()
        .filter_map(|e| e.ok().map(|e| e.path()))
        .filter(|p| p.extension().is_some_and(|x| x == "aur"))
        .collect();
    fajlok.sort();
    assert!(fajlok.len() >= 20);
    let mut hibak = Vec::new();
    for f in &fajlok {
        let ut = f.to_str().unwrap();
        let src = std::fs::read_to_string(f).unwrap();
        let fej = src.lines().next().unwrap_or("");
        let out = aurela(&["run", ut]);
        let stderr = szoveg(&out.stderr);
        let vart = if let Some(v) = fej.strip_prefix("# hiba: ") {
            let (hely, uzenet) = v.split_at(v.find(": ").expect("# hiba: sor:oszlop: üzenet"));
            format!("{}:{}: hiba{}", ut, hely, uzenet)
        } else if let Some(v) = fej.strip_prefix("# futás: ") {
            v.to_string()
        } else {
            panic!("{}: az első sor '# hiba: ...' vagy '# futás: ...' legyen", ut);
        };
        if out.status.success() || !stderr.contains(&vart) {
            hibak.push(format!("{}\n  várt:   {}\n  kapott: {}", ut, vart, stderr.trim_end()));
        }
    }
    assert!(hibak.is_empty(), "\n{}", hibak.join("\n"));
}

/// Ideiglenes fájl a tesztelő kipróbálásához; visszaadja az `aurela teszt` kimenetét és kódját.
fn tesztelo(nev: &str, src: &str, extra: &[&str]) -> (String, i32) {
    let dir = std::env::temp_dir().join(format!("aurela-tesztelo-{}-{}", nev, std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let file = dir.join("minta.aur");
    std::fs::write(&file, src).unwrap();
    let mut args = vec!["teszt", file.to_str().unwrap()];
    args.extend(extra);
    let out = aurela(&args);
    let _ = std::fs::remove_dir_all(Path::new(&dir));
    (szoveg(&out.stdout), out.status.code().unwrap_or(-1))
}

const MINTA: &str = "\
use io (print)

fn rossz() -> int!
    return hiba(\"nem megy\")

test \"sikeres\"
    assert 1 + 1 == 2

test \"bukik értékekkel\"
    xs := [1, 2, 3]
    print(\"napló\")
    assert xs.szelet(0, 1) == [2], \"a szelet\"

test \"továbbadott hiba\"
    n := try rossz()
    assert n == 1

test \"futásidejű hiba\"
    xs := [1]
    assert xs[5] == 1

fn main()
    print(\"a main nem fut le teszteléskor\")
";

#[test]
fn tesztelo_jelenti_a_hibakat() {
    let (out, code) = tesztelo("hibak", MINTA, &[]);
    assert_eq!(code, 1, "{}", out);
    assert!(out.contains("  ok    sikeres"), "{}", out);
    assert!(out.contains("  HIBA  bukik értékekkel"), "{}", out);
    assert!(out.contains("12. sor: assert xs.szelet(0, 1) == [2], \"a szelet\""), "{}", out);
    assert!(out.contains("a szelet\n"), "{}", out);
    assert!(out.contains("bal:  [1]"), "{}", out);
    assert!(out.contains("jobb: [2]"), "{}", out);
    assert!(out.contains("--- a teszt kimenete ---\n        napló"), "{}", out);
    assert!(out.contains("  HIBA  továbbadott hiba\n        nem megy"), "{}", out);
    assert!(out.contains("futásidejű hiba (20. sor): index a határon kívül"), "{}", out);
    assert!(out.contains("4 teszt: 1 sikeres, 3 hibás"), "{}", out);
    assert!(!out.contains("a main nem fut le"), "{}", out);
}

#[test]
fn tesztelo_szuro() {
    let (out, code) = tesztelo("szuro", MINTA, &["--szuro", "siker"]);
    assert_eq!(code, 0, "{}", out);
    assert!(out.contains("1 teszt: 1 sikeres, 0 hibás"), "{}", out);
}

#[test]
fn tesztelo_forditasi_hiba() {
    let (out, code) = tesztelo("fordhiba", "test \"x\"\n    assert 1 == \"a\"\n", &[]);
    assert_eq!(code, 1, "{}", out);
    assert!(out.contains("a fájl nem fordul le"), "{}", out);
    assert!(out.contains("minta.aur:2:"), "{}", out);
}

#[test]
fn a_tesztblokk_nem_kerul_a_programba() {
    // a build / run nem fordítja le a tesztblokkokat, a program a szokásos módon fut
    let dir = std::env::temp_dir().join(format!("aurela-tesztelo-run-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let file = dir.join("minta.aur");
    std::fs::write(&file, MINTA).unwrap();
    let out = aurela(&["run", file.to_str().unwrap()]);
    let _ = std::fs::remove_dir_all(&dir);
    assert!(out.status.success(), "{}", szoveg(&out.stderr));
    assert_eq!(szoveg(&out.stdout), "a main nem fut le teszteléskor\n");
}

// ---- statikus fordítás ----

fn ideiglenes(nev: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("aurela-{}-{}", nev, std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    dir
}

/// Nincs-e a binárisban dinamikus betöltő (PT_INTERP): statikus binárisban nem lehet.
fn statikus_binaris(ut: &Path) -> bool {
    let b = std::fs::read(ut).unwrap();
    let van = |minta: &[u8]| b.windows(minta.len()).any(|w| w == minta);
    b.starts_with(b"\x7fELF") && !van(b"/ld-linux") && !van(b"/ld-musl")
}

#[test]
fn statikus_musl() {
    // musl-lel: a hello megosztott könyvtár nélkül fut; musl nélkül: érthető hibaüzenet
    let dir = ideiglenes("statikus-musl");
    let exe = dir.join("hello");
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["build", "--statikus", "examples/hello.aur", "-o", exe.to_str().unwrap()])
        .env_remove("AURELA_STATIKUS_CC")
        .output()
        .unwrap();
    let stderr = szoveg(&out.stderr);
    let van_musl = ["musl-clang", "musl-gcc"].iter().any(|p| {
        std::env::var_os("PATH")
            .map(|ps| std::env::split_paths(&ps).any(|d| d.join(p).is_file()))
            .unwrap_or(false)
    });
    if van_musl {
        assert!(out.status.success(), "{}", stderr);
        assert!(statikus_binaris(&exe));
        let fut = Command::new(&exe).output().unwrap();
        assert_eq!(szoveg(&fut.stdout), "Szia, Aurela!\n");
    } else {
        assert!(!out.status.success());
        assert!(stderr.contains("musl libc kell"), "{}", stderr);
        assert!(stderr.contains("AURELA_STATIKUS_CC"), "{}", stderr);
    }
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn statikus_sajat_kontextusvaltoval() {
    // A statikus fordítás útja musl nélkül is kipróbálható a rendszer statikus libc-jével:
    // a feladatok ilyenkor is a saját kontextusváltóval futnak, mint musl alatt.
    if !Path::new("/usr/lib/libc.a").exists() && !Path::new("/usr/lib/x86_64-linux-gnu/libc.a").exists() {
        eprintln!("kihagyva: nincs statikus libc a gépen");
        return;
    }
    let dir = ideiglenes("statikus-ctx");
    for pelda in ["hello", "async", "gpu"] {
        let forras = format!("examples/{}.aur", pelda);
        let exe = dir.join(pelda);
        let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
            .args(["build", "--statikus", &forras, "-o", exe.to_str().unwrap()])
            .env("AURELA_STATIKUS_CC", "clang")
            .output()
            .unwrap();
        assert!(out.status.success(), "{}: {}", pelda, szoveg(&out.stderr));
        assert!(statikus_binaris(&exe), "{}", pelda);
        let st = Command::new(&exe).output().unwrap();
        let dy = aurela(&["run", &forras]);
        assert!(st.status.success(), "{}: {}", pelda, szoveg(&st.stderr));
        assert_eq!(szoveg(&st.stdout), szoveg(&dy.stdout), "{}", pelda);
    }
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn statikus_es_debug_nem_fer_ossze() {
    let out = aurela(&["build", "--statikus", "--profil", "debug", "examples/hello.aur", "-o", "/dev/null"]);
    assert!(!out.status.success());
    assert!(szoveg(&out.stderr).contains("debug profillal"), "{}", szoveg(&out.stderr));
}

#[test]
fn csak_a_hasznalt_retegek_fordulnak_be() {
    // a hello nem használ fájlt, külső programot és GPU-t: ezek a rétegek kimaradnak
    let dir = ideiglenes("retegek");
    let exe = dir.join("hello");
    let out = aurela(&["build", "--profil", "safe", "examples/hello.aur", "-o", exe.to_str().unwrap()]);
    assert!(out.status.success(), "{}", szoveg(&out.stderr));
    let b = std::fs::read(&exe).unwrap();
    let van = |minta: &[u8]| b.windows(minta.len()).any(|w| w == minta);
    assert!(!van(b"libOpenCL"), "a gpu réteg bekerült a hello-ba");
    assert!(!van(b"aur_rendszer_"), "az io réteg bekerült a hello-ba");
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn leendo_kulcsszo_figyelmeztetes() {
    // az enum és a match a 2.3 óta kulcsszó: névként fordítási hiba
    let dir = ideiglenes("kulcsszo");
    let file = dir.join("main.aur");
    std::fs::write(&file, "use io\nfn main()\n    match := 1\n").unwrap();
    let out = aurela(&["run", file.to_str().unwrap()]);
    let _ = std::fs::remove_dir_all(&dir);
    assert!(!out.status.success());
    assert!(szoveg(&out.stderr).contains("main.aur:3:"), "{}", szoveg(&out.stderr));
}

#[test]
fn mero_ment_es_osszevet() {
    let dir = ideiglenes("mero");
    let prog = dir.join("gyors.aur");
    std::fs::write(&prog, "use io\nfn main()\n    io.print(1)\n").unwrap();
    let alap = dir.join("alap.txt");
    let out = aurela(&["mer", prog.to_str().unwrap(), "--ismetles", "2", "--profil", "safe", "--ment", alap.to_str().unwrap()]);
    assert!(out.status.success(), "{}", szoveg(&out.stderr));
    let mentett = std::fs::read_to_string(&alap).unwrap();
    assert!(mentett.lines().any(|l| l.starts_with("gyors\t")), "{}", mentett);
    // egy irreálisan gyors alaphoz képest a program lassabbnak látszik
    std::fs::write(&alap, "# alap\ngyors\t0.001\n").unwrap();
    let out = aurela(&["mer", prog.to_str().unwrap(), "--ismetles", "1", "--profil", "safe", "--osszevet", alap.to_str().unwrap()]);
    let stdout = szoveg(&out.stdout);
    assert!(out.status.success(), "{}", szoveg(&out.stderr));
    assert!(stdout.contains("LASSABB"), "{}", stdout);
    assert!(stdout.contains("1 program a(z) 10%-os küszöbnél jobban lassabb"), "{}", stdout);
    let _ = std::fs::remove_dir_all(&dir);
}

// ---- az Aurela Linux héja (aurela-linux/nxsh) ----

fn nxsh_binaris() -> PathBuf {
    static KESZ: std::sync::OnceLock<PathBuf> = std::sync::OnceLock::new();
    KESZ.get_or_init(|| {
        let dir = ideiglenes("nxsh");
        let exe = dir.join("nxsh");
        let out = aurela(&["build", "--profil", "safe", "aurela-linux/nxsh/main.aur", "-o", exe.to_str().unwrap()]);
        assert!(out.status.success(), "{}", szoveg(&out.stderr));
        exe
    })
    .clone()
}

fn nxsh(sor: &str) -> (String, String, i32) {
    let out = Command::new(nxsh_binaris()).args(["-c", sor]).env("NXSH_PROBA", "igen").output().unwrap();
    (szoveg(&out.stdout), szoveg(&out.stderr), out.status.code().unwrap_or(-1))
}

#[test]
fn nxsh_elemzes_es_kifejtes() {
    assert_eq!(nxsh("ir a 'b  c' \"d $NXSH_PROBA\" e\\ f").0, "a b  c d igen e f\n");
    assert_eq!(nxsh("ir '$NXSH_PROBA' ${NXSH_PROBA}x $NINCS_ILYEN.").0, "$NXSH_PROBA igenx .\n");
    assert_eq!(nxsh("X=1; ir $X # megjegyzés").0, "1\n");
    assert_eq!(nxsh("false; ir $?; true; ir $?").0, "1\n0\n");
    let (ki, _, kod) = nxsh("ir \"lezáratlan");
    assert_eq!((ki.as_str(), kod), ("", 2));
}

#[test]
fn nxsh_lancolas_es_cso() {
    assert_eq!(nxsh("false && ir nem; false || ir vagy; true && ir es").0, "vagy\nes\n");
    assert_eq!(nxsh("printf 'b\\na\\n' | sort | tr a-z A-Z").0, "A\nB\n");
    assert_eq!(nxsh("ir csobol | tr a-z A-Z").0, "CSOBOL\n");
    let (_, hiba, kod) = nxsh("nincs-ilyen-program-xyz");
    assert_eq!(kod, 127);
    assert!(hiba.contains("nxsh: nincs-ilyen-program-xyz: parancs nem található"), "{}", hiba);
}

#[test]
fn nxsh_atiranyitas() {
    let dir = ideiglenes("nxsh-atir");
    let f = dir.join("ki.txt");
    let f = f.to_str().unwrap();
    let (ki, _, _) = nxsh(&format!(
        "ir egy > {f}; ir ketto >> {f}; sh -c 'echo hiba >&2' 2>> {f}; tr a-z A-Z < {f}; ls /nincs-ilyen 2>/dev/null || ir elnyelve"
    ));
    assert_eq!(ki, "EGY\nKETTO\nHIBA\nelnyelve\n");
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn nxsh_beepitettek() {
    assert_eq!(nxsh("be /tmp && hol; be /; hol; be -").0, "/tmp\n/\n/tmp\n");
    assert_eq!(nxsh("valtozo A=5; ir $A; felejt A; ir [$A]").0, "5\n[]\n");
    assert_eq!(nxsh("alnev ki='ir alnevbol'; ki").0, "alnevbol\n");
    assert!(nxsh("tipus ir").0.contains("ir: beépített parancs"));
    assert!(nxsh("segitseg").0.contains("Tab: kiegészítés"));
    assert!(nxsh("jelez -l").0.contains("15) SIGTERM"));
    let (_, hiba, kod) = nxsh("kill -NINCS 1");
    assert_eq!(kod, 2);
    assert!(hiba.contains("ismeretlen jelzés"), "{}", hiba);
    assert_eq!(nxsh("kilep 7; ir nem").2, 7);
    // Aurela Linuxon (az 1-es folyamat az Aurela initje) a `kikapcsol` valóban leállítaná a gépet:
    // ott ez az ellenőrzés kimarad.
    let aurela_linux = std::fs::read_to_string("/proc/1/comm").map(|s| s.trim() == "init").unwrap_or(false)
        && std::path::Path::new("/etc/szolgaltatasok").exists();
    if !aurela_linux {
        let (_, hiba, kod) = nxsh("kikapcsol");
        assert_eq!(kod, 1);
        assert!(hiba.contains("csak az Aurela Linuxon működik"), "{}", hiba);
    }
}

#[test]
fn nxsh_bemenetrol_es_parancsfajlbol() {
    use std::io::Write;
    let mut p = Command::new(nxsh_binaris())
        .stdin(std::process::Stdio::piped())
        .stdout(std::process::Stdio::piped())
        .spawn()
        .unwrap();
    p.stdin.take().unwrap().write_all(b"ir egy\nir ket to\nkilep 4\nir nem\n").unwrap();
    let out = p.wait_with_output().unwrap();
    assert_eq!(szoveg(&out.stdout), "egy\nket to\n");
    assert_eq!(out.status.code(), Some(4));
    let dir = ideiglenes("nxsh-fajl");
    let f = dir.join("p.sh");
    std::fs::write(&f, "#!/bin/sh\nir $0 $1 $2 $#\n").unwrap();
    let out = Command::new(nxsh_binaris()).args([f.to_str().unwrap(), "a", "b"]).output().unwrap();
    assert_eq!(szoveg(&out.stdout), format!("{} a b 2\n", f.display()));
    let _ = std::fs::remove_dir_all(&dir);
}

// ---- külső (C) függvények ----

#[test]
fn zlib_peldaprogram() {
    let van_libz = ["/usr/lib/libz.so", "/usr/lib64/libz.so", "/usr/lib/x86_64-linux-gnu/libz.so"]
        .iter()
        .any(|p| Path::new(p).exists());
    if !van_libz {
        eprintln!("kihagyva: nincs libz a gépen");
        return;
    }
    let out = aurela(&["run", "examples/zlib/main.aur"]);
    assert!(out.status.success(), "{}", szoveg(&out.stderr));
    assert_eq!(szoveg(&out.stdout), "1400 bájt -> 27 bájt\ntrue\nhiba: sérült adat\n");
}

#[test]
fn hianyzo_c_konyvtar() {
    let dir = ideiglenes("kulso-hiany");
    let file = dir.join("main.aur");
    std::fs::write(&file, "unsafe module main\nextern \"aurelanincsilyen\" fn f() -> int\nfn main()\n    x := f()\n").unwrap();
    let out = aurela(&["run", file.to_str().unwrap()]);
    let _ = std::fs::remove_dir_all(&dir);
    let hiba = szoveg(&out.stderr);
    assert!(!out.status.success());
    assert!(hiba.contains("a(z) 'aurelanincsilyen' C-könyvtár nem található a szerkesztéshez"), "{}", hiba);
}

#[test]
fn nxsh_hejnyelv() {
    let script = r#"
x=5
if [ $x -gt 3 ]; then ir nagy; elif [ $x -eq 3 ]; then ir harom; else ir kicsi; fi
for i in 1 2 3; do ir "kor $i"; done
n=0
while [ $n -lt 10 ]; do
    n=$((n + 1))
    if [ $n -eq 2 ]; then continue; fi
    if test $n -ge 4; then break; fi
    ir "n=$n"
done
until [ $n -le 0 ]; do n=$((n - 2)); done
ir "vége n=$n"
fakt() {
    if [ $1 -le 1 ]; then ir 1; return 0; fi
    local elozo=$(fakt $(( $1 - 1 )))
    ir $(( $1 * elozo ))
}
ir "fakt: $(fakt 6)"
f() { local e=bent; ir "f: $e"; return 3; }
e=kint
f; ir "kód=$? e=$e"
for szo in $(ir alma körte); do ir "- $szo"; done
p() { ir "$# $1"; shift; ir "$1"; }
p egy ketto
! false && { ir a; ir b; }
"#;
    let (ki, hiba, kod) = nxsh(script);
    assert_eq!(kod, 0, "{}", hiba);
    assert_eq!(
        ki,
        "nagy\nkor 1\nkor 2\nkor 3\nn=1\nn=3\nvége n=0\nfakt: 720\nf: bent\nkód=3 e=kint\n- alma\n- körte\n2 egy\nketto\na\nb\n"
    );
    let (_, hiba, kod) = nxsh("if true; then ir a");
    assert_eq!(kod, 2);
    assert!(hiba.contains("szintaxishiba: váratlan vége (hiányzik: elif / else / fi)"), "{}", hiba);
    let (_, hiba, _) = nxsh("ir a; fi");
    assert!(hiba.contains("váratlan 'fi'"), "{}", hiba);
    assert_eq!(nxsh("ir $(( (2 + 3) * 4 % 7 )) $((10 / 3)) $((1 < 2 && 3 > 4))").0, "6 3 0\n");
}

#[test]
fn nxsh_magyar_parancsok() {
    // a 2.0-s nxsh minden magyar parancsa megvan, és a súgóban is szerepel
    let regi = [
        "be", "fel", "haza", "vissza", "hol", "lista", "fa", "mutat", "lapoz", "eleje", "vege", "masol", "mozgat",
        "atnevez", "torol", "mappa", "uj", "szimlink", "jog", "tulaj", "meret", "tomorit", "kibont", "szerk",
        "megnyit", "keres", "talal", "ir", "kiir", "szamol", "rendez", "egyedi", "csere", "szamit", "futok",
        "leallit", "hely", "memoria", "ido", "naptar", "ki", "gep", "letolt", "var", "tisztit", "valtozo", "felejt",
        "alnev", "forras", "frissit", "tipus", "elozmeny", "kilep", "segitseg",
    ];
    let sugo = nxsh("segitseg").0;
    for p in regi {
        assert!(sugo.contains(&format!("\n  {} ", p)), "hiányzik a súgóból: {}", p);
        let (ki, hiba, kod) = nxsh(&format!("tipus {}", p));
        assert_eq!(kod, 0, "{}: {}", p, hiba);
        assert!(!ki.contains("nem található"), "{}", ki);
    }
    assert!(nxsh("segitseg masol").0.contains("másolás (könyvtárat is), rákérdez (cp -riv)"));
    // natív beépítettek
    assert_eq!(nxsh("szamit '2.5*4'; szamit '2^10 - (3 + 4) * 2'; szamit 1,5+1").0, "10\n1010\n2.5\n");
    assert!(nxsh("szamit 1/0").1.contains("osztás nullával"));
    let dir = ideiglenes("nxsh-fa");
    std::fs::create_dir_all(dir.join("a/b")).unwrap();
    std::fs::write(dir.join("a/b/y.txt"), "").unwrap();
    std::fs::write(dir.join("z.txt"), "").unwrap();
    let ut = dir.to_str().unwrap();
    assert_eq!(
        nxsh(&format!("be {ut} && fa")).0,
        ".\n├── a/\n│   └── b/\n│       └── y.txt\n└── z.txt\n\n2 könyvtár, 2 fájl\n"
    );
    // átíró parancs csőben is
    assert_eq!(nxsh(&format!("be {ut} && talal TXT | rendez")).0, "./a/b/y.txt\n./z.txt\n");
    assert!(nxsh("kibont x.rar").1.contains("ismeretlen archívumformátum"));
    assert_eq!(nxsh("var 0.1 && ir vart").0, "vart\n");
    let _ = std::fs::remove_dir_all(&dir);
}

// ---- az Aurela Linux alapeszközei (aurela-linux/eszkozok) ----

#[test]
fn alapeszkozok() {
    let dir = ideiglenes("alap");
    let alap = dir.join("alap");
    let out = aurela(&["build", "--profil", "safe", "aurela-linux/eszkozok/main.aur", "-o", alap.to_str().unwrap()]);
    assert!(out.status.success(), "{}", szoveg(&out.stderr));
    let bin = dir.join("bin");
    std::fs::create_dir_all(&bin).unwrap();
    let lista = szoveg(&Command::new(&alap).arg("--lista").output().unwrap().stdout);
    for e in lista.lines() {
        std::os::unix::fs::symlink(&alap, bin.join(e)).unwrap();
    }
    let munka = dir.join("munka");
    std::fs::create_dir_all(munka.join("d/al")).unwrap();
    std::fs::write(munka.join("gy.txt"), "alma\nkörte\nalma\nbanán\n10\n9\n").unwrap();
    std::fs::write(munka.join("d/a.txt"), "szia\n").unwrap();
    let sh = |parancs: &str| -> String {
        let out = Command::new("/bin/sh")
            .args(["-c", parancs])
            .current_dir(&munka)
            .env("PATH", &bin)
            .output()
            .unwrap();
        szoveg(&out.stdout) + &szoveg(&out.stderr)
    };
    assert_eq!(sh("ls"), "d\ngy.txt\n");
    assert!(sh("ls -lah --color=auto --group-directories-first").contains("gy.txt"));
    assert_eq!(sh("cat -n gy.txt | head -2"), "     1\talma\n     2\tkörte\n");
    assert_eq!(sh("sort gy.txt | uniq -c | head -3"), "      1 10\n      1 9\n      2 alma\n");
    assert_eq!(sh("sort -n gy.txt | tail -1; sort -r -u gy.txt | head -1"), "10\nkörte\n");
    assert_eq!(sh("grep -n alma gy.txt; grep -c 'a.*a' gy.txt; grep -i KÖR gy.txt"), "1:alma\n3:alma\n2\nkörte\n");
    assert_eq!(sh("grep -v -E '^[0-9]+$' gy.txt | wc -l; grep -r szia ."), "      4\n./d/a.txt:szia\n");
    assert_eq!(sh("cp -r d e && mv e f && ls f && rm -r f && ls"), "a.txt\nal\nd\ngy.txt\n");
    assert_eq!(sh("mkdir -p x/y && touch x/y/t && chmod u+x,go-w x/y/t"), "");
    assert!(sh("ls -l x/y/t").starts_with("-rwxr--r--"));
    assert_eq!(sh("find . -name '*.txt' | sort"), "./d/a.txt\n./gy.txt\n");
    assert_eq!(sh("printf '%s=%05d|%-3s|\\n' a 42 b"), "a=00042|b  |\n");
    assert_eq!(sh("wc -l gy.txt d/a.txt"), "      6 gy.txt\n      1 d/a.txt\n      7 összesen\n");
    assert!(sh("rm d").contains("rm: a(z) 'd' könyvtár (törléséhez: -r)"));
    assert!(sh("ls nincs").contains("ls: nincs: nincs ilyen fájl vagy könyvtár"));
    assert!(sh("ps").starts_with("FELH        PID"));
    assert!(sh("date +%F").len() == 11);
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn alapeszkozok_sed_tar_gzip() {
    let dir = ideiglenes("alap2");
    let alap = dir.join("alap");
    let out = aurela(&["build", "--profil", "safe", "aurela-linux/eszkozok/main.aur", "-o", alap.to_str().unwrap()]);
    assert!(out.status.success(), "{}", szoveg(&out.stderr));
    let bin = dir.join("bin");
    std::fs::create_dir_all(&bin).unwrap();
    for e in ["sed", "tar", "gzip", "gunzip", "cat", "less", "ls", "mkdir"] {
        std::os::unix::fs::symlink(&alap, bin.join(e)).unwrap();
    }
    let munka = dir.join("munka");
    std::fs::create_dir_all(munka.join("fa/al")).unwrap();
    std::fs::write(munka.join("s.txt"), "alma fa\nkörte\nalma alma\nbanán\n").unwrap();
    std::fs::write(munka.join("fa/al/x.txt"), "ikszek\n".repeat(100)).unwrap();
    let sh = |parancs: &str| -> String {
        let out = Command::new("/bin/sh").args(["-c", parancs]).current_dir(&munka).env("PATH", &bin).output().unwrap();
        szoveg(&out.stdout) + &szoveg(&out.stderr)
    };
    assert_eq!(sh("sed 's/alma/[&]/g' s.txt"), "[alma] fa\nkörte\n[alma] [alma]\nbanán\n");
    assert_eq!(sh("sed -n '/körte/,/banán/p' s.txt"), "körte\nalma alma\nbanán\n");
    assert_eq!(sh("sed '2d;$d' s.txt"), "alma fa\nalma alma\n");
    assert_eq!(sh("sed -i 's/banán/BANÁN/' s.txt && cat s.txt | sed -n '$p'"), "BANÁN\n");
    assert!(sh("sed 's/x' s.txt").contains("lezáratlan kifejezés"));
    assert_eq!(sh("gzip -k s.txt && gunzip -c s.txt.gz | sed -n 1p"), "alma fa\n");
    assert_eq!(sh("tar -czf a.tar.gz fa && mkdir ki && tar -xzf a.tar.gz -C ki && cat ki/fa/al/x.txt | sed -n '100p'"), "ikszek\n");
    assert_eq!(sh("tar -tzf a.tar.gz"), "fa/\nfa/al/\nfa/al/x.txt\n");
    // a /bin/sh lehet az nxsh is (Aurela Linuxon), amelyben nincs printf: a bemenet fájlból jön
    std::fs::write(munka.join("ab.txt"), "a\nb\n").unwrap();
    assert_eq!(sh("cat ab.txt | less"), "a\nb\n");
    let _ = std::fs::remove_dir_all(&dir);
}

/// A BPF-példák lefordulnak (a BPF-háttér, az ELF-olvasó és a beágyazás); a kernelbe töltést és
/// a csomageldobást az aurela-linux/proba.sh ellenőrzi QEMU-ban (ahhoz root kell).
#[test]
fn bpf_peldak_fordulnak() {
    let dir = std::env::temp_dir().join(format!("aurela-bpf-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for (forras, nev) in [("examples/szuro/main.aur", "szuro"), ("examples/figyelo/main.aur", "figyelo")] {
        let ki = dir.join(nev);
        let out = aurela(&["build", forras, "-o", ki.to_str().unwrap()]);
        assert!(out.status.success(), "{}: {}", forras, szoveg(&out.stderr));
    }
    // önálló BPF-objektum: ELF, az aurela/0 szekcióval
    let obj = dir.join("szuro.bpf.o");
    let out = aurela(&["build", "--cel", "bpf", "examples/szuro/szuro.aur", "-o", obj.to_str().unwrap()]);
    assert!(out.status.success(), "{}", szoveg(&out.stderr));
    let elf = std::fs::read(&obj).unwrap();
    assert_eq!(&elf[0..4], b"\x7fELF");
    assert!(elf.windows(8).any(|w| w == b"aurela/0"));
    let _ = std::fs::remove_dir_all(&dir);
}

/// Az Aurela Linux közös könyvtárai (aurela-linux/konyvtar: kivonat, ed25519, json, http) a saját
/// próbáikkal; a keresési utat az aurela-linux/aurela.toml adja. A rendszerprogramok lefordulnak.
#[test]
fn aurela_linux_konyvtarak() {
    for cel in ["aurela-linux/konyvtar/proba", "aurela-linux/konyvtar/kevero.aur"] {
        let out = aurela(&["teszt", cel]);
        let stdout = szoveg(&out.stdout);
        assert!(out.status.success() && stdout.contains(" 0 hibás"), "{}: {}\n{}", cel, stdout, szoveg(&out.stderr));
    }
    let dir = std::env::temp_dir().join(format!("aurela-linux-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for prog in ["csomag", "halozat", "tuzfal", "init", "orszem", "telepito", "lemezkep"] {
        let ki = dir.join(prog);
        let forras = format!("aurela-linux/{}/main.aur", prog);
        let out = aurela(&["build", &forras, "-o", ki.to_str().unwrap()]);
        assert!(out.status.success(), "{}: {}", forras, szoveg(&out.stderr));
    }
    let _ = std::fs::remove_dir_all(&dir);
}

/// A grafikus felület (aurela-linux: xszerver, xinit, konzol, xterminal, ablakkezelo, xora): a modulok
/// tesztjei (régiók, színnevek, billentyűzet, a terminálok VT-értelmezője, protokoll-segédek), majd
/// az Aurelában írt xinit indítja a fej nélküli Xaurelát, alatta az Aurelában írt próbaklienst
/// (aurela-linux/proba/xkliens.aur): ablak, háttér, rajzolás, másolás, kitakarás, betű, atom,
/// tulajdonság, billentyűtérkép, mutató. A framebufferes futást az aurela-linux/proba.sh 8. része
/// ellenőrzi QEMU-ban.
#[test]
fn aurela_linux_x() {
    for cel in ["aurela-linux/xszerver", "aurela-linux/xterminal/vt.aur", "aurela-linux/konzol", "aurela-linux/nxsh/sorszerk.aur", "aurela-linux/konyvtar/xproto.aur"] {
        let out = aurela(&["teszt", cel]);
        let stdout = szoveg(&out.stdout);
        assert!(out.status.success() && stdout.contains(" 0 hibás"), "{}: {}\n{}", cel, stdout, szoveg(&out.stderr));
    }
    let dir = std::env::temp_dir().join(format!("aurela-x-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for (forras, nev) in [
        ("aurela-linux/xszerver/main.aur", "Xaurela"),
        ("aurela-linux/xinit/main.aur", "xinit"),
        ("aurela-linux/proba/xkliens.aur", "xkliens"),
        ("aurela-linux/xterminal/main.aur", "xterminal"),
        ("aurela-linux/konzol/main.aur", "konzol"),
        ("aurela-linux/ablakkezelo/main.aur", "ablakkezelo"),
        ("aurela-linux/xora/main.aur", "xora"),
    ] {
        let out = aurela(&["build", forras, "-o", dir.join(nev).to_str().unwrap()]);
        assert!(out.status.success(), "{}: {}", forras, szoveg(&out.stderr));
    }
    // egy szabad kijelzőszám
    let mut n = 60 + std::process::id() % 200;
    while std::path::Path::new(&format!("/tmp/.X{}-lock", n)).exists() || std::path::Path::new(&format!("/tmp/.X11-unix/X{}", n)).exists() {
        n += 1;
    }
    let out = std::process::Command::new(dir.join("xinit"))
        .arg(dir.join("xkliens"))
        .arg("--")
        .arg(dir.join("Xaurela"))
        .arg(format!(":{}", n))
        .args(["-fej-nelkul", "-meret", "320x240"])
        .output()
        .unwrap();
    let stdout = szoveg(&out.stdout);
    assert!(out.status.success() && stdout.contains("x-proba: kész"), "{}\n{}", stdout, szoveg(&out.stderr));
    assert!(!std::path::Path::new(&format!("/tmp/.X{}-lock", n)).exists(), "a szerver nem állt le");
    let _ = std::fs::remove_dir_all(&dir);
}

/// A böngésző (aurela-linux/bongeszo): a modulok tesztjei (URL, kódolások, HTML- és CSS-elemzés,
/// kaszkád, TrueType, elrendezés, rajzlista, PNG / GIF / JPEG), a titkosítás (ChaCha20-Poly1305,
/// AES-128-GCM, HMAC, HKDF – szabványos tesztvektorokkal) és a tanúsítványok (nagyszám-aritmetika,
/// RSA PKCS#1 / PSS és ECDSA P-256 / P-384 a Python cryptography vektoraival, X.509-lánc
/// RSA → P-384 → P-256: gépnév, idő, hamisított aláírás); majd fej nélkül egy helyi oldal képe:
/// a piros doboz, a lebegő kék doboz és a szöveg a helyén. Betűk (Liberation / DejaVu) nélkül a
/// kép kimarad. A böngészőablakot az aurela-linux/proba.sh 8. része ellenőrzi QEMU-ban.
#[test]
fn aurela_linux_bongeszo() {
    for cel in ["aurela-linux/bongeszo", "aurela-linux/konyvtar/titkos.aur", "aurela-linux/konyvtar/nagyszam.aur", "aurela-linux/konyvtar/alairas.aur", "aurela-linux/konyvtar/x509.aur"] {
        let out = aurela(&["teszt", cel]);
        let stdout = szoveg(&out.stdout);
        assert!(out.status.success() && stdout.contains(" 0 hibás"), "{}: {}\n{}", cel, stdout, szoveg(&out.stderr));
    }
    let dir = std::env::temp_dir().join(format!("aurela-bongeszo-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let bin = dir.join("bongeszo");
    let out = aurela(&["build", "aurela-linux/bongeszo/main.aur", "-o", bin.to_str().unwrap()]);
    assert!(out.status.success(), "{}", szoveg(&out.stderr));
    let betu = ["/usr/share/fonts/liberation", "/usr/share/fonts/TTF", "/usr/share/fonts/truetype/liberation", "/usr/share/fonts/truetype/dejavu"]
        .iter()
        .any(|d| std::path::Path::new(&format!("{}/LiberationSans-Regular.ttf", d)).exists() || std::path::Path::new(&format!("{}/DejaVuSans.ttf", d)).exists());
    if betu {
        let lap = dir.join("lap.html");
        std::fs::write(&lap, "<!DOCTYPE html><title>Próba</title><style>body{margin:0;font-family:sans-serif}#p{width:200px;height:100px;background:#ff0000}#k{float:right;width:50px;height:50px;background:rgb(0,0,255)}p{margin:0}</style><div id=p></div><div id=k></div><p>Árvíztűrő tükörfúrógép</p>").unwrap();
        let kep = dir.join("lap.ppm");
        let out = std::process::Command::new(&bin)
            .args(["--kep", &format!("file://{}", lap.display()), kep.to_str().unwrap(), "400"])
            .output()
            .unwrap();
        let stdout = szoveg(&out.stdout);
        assert!(out.status.success() && stdout.contains("Próba | 400x"), "{}\n{}", stdout, szoveg(&out.stderr));
        let d = std::fs::read(&kep).unwrap();
        // P6\n400 h\n255\n
        let mut sorok = 0;
        let mut kezd = 0;
        for (i, b) in d.iter().enumerate() {
            if *b == b'\n' {
                sorok += 1;
                if sorok == 3 {
                    kezd = i + 1;
                    break;
                }
            }
        }
        let pont = |x: usize, y: usize| -> [u8; 3] {
            let i = kezd + (y * 400 + x) * 3;
            [d[i], d[i + 1], d[i + 2]]
        };
        assert_eq!(pont(100, 50), [255, 0, 0], "a piros doboz");
        assert_eq!(pont(380, 120), [0, 0, 255], "a jobbra lebegő kék doboz");
        assert_eq!(pont(300, 50), [255, 255, 255], "a háttér");
        // a szöveg sora a doboz alatt: sötét képpontok
        let sotet = (0..300).flat_map(|x| (100..120).map(move |y| (x, y))).filter(|&(x, y)| pont(x, y)[0] < 100).count();
        assert!(sotet > 50, "a szöveg nem látszik ({} sötét pont)", sotet);
    }
    let _ = std::fs::remove_dir_all(&dir);
}

/// Egy saját modul elfedi az azonos nevű beépített modult (a 2.0-s programok saját `halo`
/// modulja miatt); a többi beépített modul közben elérhető marad.
#[test]
fn sajat_modul_elfedi_a_beepitettet() {
    let out = aurela(&["run", "tests/elfedes/main.aur"]);
    assert!(out.status.success(), "{}", szoveg(&out.stderr));
    assert_eq!(szoveg(&out.stdout), "a saját bpf modul\n127.0.0.1\n");
}

/// Az eszközök: formázó (idempotens, --ellenoriz), dokumentáció-generátor, nyelvi szerver.
#[test]
fn eszkozok_fmt_doksi_lsp() {
    use std::io::{Read, Write};
    let dir = std::env::temp_dir().join(format!("aurela-eszkoz-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let f = dir.join("pelda.aur");
    std::fs::write(&f, "# Példamodul.\nmodule pelda\n\n# Két szám összege.\npub fn osszeg(a:int,b :int)->int\n  return a+b\n").unwrap();
    // formázás, majd az ellenőrzés már nem talál változtatnivalót
    let out = aurela(&["fmt", f.to_str().unwrap()]);
    assert!(out.status.success(), "{}", szoveg(&out.stderr));
    assert_eq!(std::fs::read_to_string(&f).unwrap(), "# Példamodul.\nmodule pelda\n\n# Két szám összege.\npub fn osszeg(a: int, b: int) -> int\n    return a + b\n");
    assert!(aurela(&["fmt", "--ellenoriz", f.to_str().unwrap()]).status.success());
    // dokumentáció
    let out = aurela(&["doksi", f.to_str().unwrap()]);
    let md = szoveg(&out.stdout);
    assert!(md.contains("## modul pelda") && md.contains("pub fn osszeg(a: int, b: int) -> int") && md.contains("Két szám összege."), "{}", md);
    // nyelvi szerver: hibás, nem mentett szöveg → diagnosztika a hiba sorával
    let mut p = std::process::Command::new(env!("CARGO_BIN_EXE_aurela"))
        .arg("lsp")
        .stdin(std::process::Stdio::piped())
        .stdout(std::process::Stdio::piped())
        .spawn()
        .unwrap();
    let uri = format!("file://{}", f.display());
    let uzenetek = [
        r#"{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}"#.to_string(),
        format!(r#"{{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{{"textDocument":{{"uri":"{}","text":"pub fn f() -> int\n    return \"x\"\n"}}}}}}"#, uri),
        r#"{"jsonrpc":"2.0","id":2,"method":"shutdown"}"#.to_string(),
        r#"{"jsonrpc":"2.0","method":"exit"}"#.to_string(),
    ];
    let be = p.stdin.as_mut().unwrap();
    for u in &uzenetek {
        write!(be, "Content-Length: {}\r\n\r\n{}", u.len(), u).unwrap();
    }
    drop(p.stdin.take());
    let mut ki = String::new();
    p.stdout.take().unwrap().read_to_string(&mut ki).unwrap();
    assert!(p.wait().unwrap().success());
    assert!(ki.contains("documentSymbolProvider"), "{}", ki);
    assert!(ki.contains(r#""line":1"#) && ki.contains("típushiba"), "{}", ki);
    let _ = std::fs::remove_dir_all(&dir);
}

/// aurela.toml: git-függőség (helyi `file://` tárolóból), rögzítés az aurela.lock-ban, frissítés,
/// és a függőség saját aurela.toml-jának helyi függősége.
#[test]
fn git_fuggoseg_es_rogzites() {
    let d = ideiglenes("git-fuggoseg");
    let _ = std::fs::remove_dir_all(&d);
    let tar = d.join("tarolo");
    std::fs::create_dir_all(tar.join("belso")).unwrap();
    let git = |args: &[&str]| {
        let ok = Command::new("git")
            .current_dir(&tar)
            .args(["-c", "user.name=t", "-c", "user.email=t@t"])
            .args(args)
            .output()
            .expect("git");
        assert!(ok.status.success(), "{}", szoveg(&ok.stderr));
    };
    std::fs::write(tar.join("koszon.aur"), "module koszon\nuse nagy\npub fn szia() -> string\n    return nagy.n(\"szia\") + \" 1\"\n").unwrap();
    std::fs::write(tar.join("belso/nagy.aur"), "module nagy\npub fn n(s: string) -> string\n    return s.nagybetus()\n").unwrap();
    std::fs::write(tar.join("aurela.toml"), "[fuggosegek]\nbelso = { ut = \"belso\" }\n").unwrap();
    git(&["init", "-q", "-b", "main"]);
    git(&["add", "-A"]);
    git(&["commit", "-qm", "1"]);
    let app = d.join("app");
    std::fs::create_dir_all(&app).unwrap();
    std::fs::write(app.join("aurela.toml"), format!("[fuggosegek]\nkoszon = {{ git = \"file://{}\" }}\n", tar.display())).unwrap();
    std::fs::write(app.join("main.aur"), "use io\nuse koszon\nfn main()\n    io.print(koszon.szia())\n").unwrap();
    let fut = || {
        let o = Command::new(env!("CARGO_BIN_EXE_aurela"))
            .env("AURELA_GYORSITOTAR", d.join("cache"))
            .args(["run", app.join("main.aur").to_str().unwrap()])
            .output()
            .unwrap();
        assert!(o.status.success(), "{}", szoveg(&o.stderr));
        szoveg(&o.stdout)
    };
    assert_eq!(fut(), "SZIA 1\n");
    assert!(std::fs::read_to_string(app.join("aurela.lock")).unwrap().contains("commit = \""));
    // új commit a tárolóban: a rögzítés marad, a frissítés után az új jön
    std::fs::write(tar.join("koszon.aur"), "module koszon\nuse nagy\npub fn szia() -> string\n    return nagy.n(\"szia\") + \" 2\"\n").unwrap();
    git(&["commit", "-qam", "2"]);
    assert_eq!(fut(), "SZIA 1\n");
    let o = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .env("AURELA_GYORSITOTAR", d.join("cache"))
        .args(["frissit", app.to_str().unwrap()])
        .output()
        .unwrap();
    assert!(o.status.success(), "{}", szoveg(&o.stderr));
    assert_eq!(fut(), "SZIA 2\n");
    let _ = std::fs::remove_dir_all(&d);
}

/// Önálló mód (kísérleti): libc nélküli statikus bináris, azonos kimenettel; a nem elérhető
/// képességet (async, fájl, libm) a hibaüzenet megnevezi.
#[test]
fn onallo_mod() {
    let d = ideiglenes("onallo");
    let src = d.join("p.aur");
    std::fs::write(
        &src,
        "use io\nrecord P\n    x: int\n    y: float\nfn main()\n    xs := [5, 3, 9]\n    io.print(xs.rendez())\n    io.print({\"a\": 1})\n    io.print(P(x: 1, y: 0.1 + 0.2))\n    io.print(1.0 / 3.0)\n    io.print(\"ő\".nagybetus())\n    x := \"2.5\".tort() else => 0.0\n    io.print(x * 2.0)\n    io.print(xs[5])\n",
    )
    .unwrap();
    let bin = d.join("p");
    let o = aurela(&["build", "--cel", "onallo", src.to_str().unwrap(), "-o", bin.to_str().unwrap()]);
    assert!(o.status.success(), "{}", szoveg(&o.stderr));
    assert!(statikus_binaris(&bin));
    let fut = Command::new(&bin).output().unwrap();
    let normal = aurela(&["run", src.to_str().unwrap()]);
    assert_eq!(szoveg(&fut.stdout), szoveg(&normal.stdout));
    assert_eq!(szoveg(&fut.stderr), szoveg(&normal.stderr));
    assert_eq!(fut.status.code(), Some(1));
    assert!(szoveg(&fut.stdout).contains("P(x: 1, y: 0.3)\n0.333333333333333\nŐ\n5.0\n"), "{}", szoveg(&fut.stdout));
    let rossz = d.join("r.aur");
    std::fs::write(&rossz, "use ido\nuse math\nfn main()\n    await ido.var(1)\n    x := math.sin(1.0)\n").unwrap();
    let o = aurela(&["build", "--cel", "onallo", rossz.to_str().unwrap(), "-o", d.join("r").to_str().unwrap()]);
    assert!(!o.status.success());
    let h = szoveg(&o.stderr);
    assert!(h.contains("async") && h.contains("math.sin"), "{}", h);
    let _ = std::fs::remove_dir_all(&d);
}

/// A bevezető (docs/bevezeto.md) minden példája fut: a `# fájl:` blokkok kiírva, az sh-blokkok
/// `aurela …` és `./…` sorai végrehajtva, a kimenet a következő `kimenet` blokkal azonos.
#[test]
fn bevezeto_peldai() {
    let md = std::fs::read_to_string("docs/bevezeto.md").unwrap();
    let d = ideiglenes("bevezeto");
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    let mut kimenet: Option<String> = None;
    let mut ellenorzott = 0;
    let mut resz = md.split("```");
    resz.next(); // a blokk előtti szöveg
    while let (Some(blokk), _) = (resz.next(), resz.next()) {
        let (nyelv, tart) = blokk.split_once('\n').unwrap_or((blokk, ""));
        let mut sorok = tart.lines();
        let elso = tart.lines().next().unwrap_or("");
        match nyelv {
            "aurela" | "szoveg" if elso.starts_with("# fájl: ") => {
                let ut = d.join(elso.trim_start_matches("# fájl: ").trim());
                std::fs::create_dir_all(ut.parent().unwrap()).unwrap();
                let szoveg = if nyelv == "aurela" {
                    tart.to_string()
                } else {
                    sorok.next();
                    tart.split_once('\n').map(|x| x.1).unwrap_or("").to_string()
                };
                std::fs::write(&ut, szoveg).unwrap();
            }
            "sh" => {
                let mut ki = String::new();
                for sor in sorok {
                    let parancs = sor.split('#').next().unwrap().trim();
                    let reszek: Vec<&str> = parancs.split_whitespace().collect();
                    let o = match reszek.first() {
                        Some(&"aurela") => {
                            Command::new(env!("CARGO_BIN_EXE_aurela")).args(&reszek[1..]).current_dir(&d).output().unwrap()
                        }
                        Some(p) if p.starts_with("./") => Command::new(d.join(p)).args(&reszek[1..]).current_dir(&d).output().unwrap(),
                        _ => continue,
                    };
                    assert!(o.status.success(), "{}: {}{}", parancs, szoveg(&o.stderr), szoveg(&o.stdout));
                    if reszek.get(1) != Some(&"build") {
                        ki.push_str(&szoveg(&o.stdout));
                    }
                }
                kimenet = Some(ki);
            }
            "kimenet" => {
                let k = kimenet.take().expect("kimenet-blokk parancs nélkül");
                assert_eq!(k, tart, "a bevezető egy példájának kimenete eltér");
                ellenorzott += 1;
            }
            _ => {}
        }
    }
    assert!(ellenorzott >= 8, "csak {} kimenet ellenőrizve", ellenorzott);
    let _ = std::fs::remove_dir_all(&d);
}
