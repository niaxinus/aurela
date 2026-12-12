//! Integrációs tesztek: a példaprogramok lefordítása és a kimenet ellenőrzése.

use std::process::Command;

fn run_example(name: &str) -> (String, String, i32) {
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", &format!("examples/{}.aur", name)])
        .output()
        .expect("nem indítható az aurela");
    (
        String::from_utf8_lossy(&out.stdout).into_owned(),
        String::from_utf8_lossy(&out.stderr).into_owned(),
        out.status.code().unwrap_or(-1),
    )
}

#[test]
fn hello() {
    let (out, err, code) = run_example("hello");
    assert_eq!(code, 0, "{}", err);
    assert_eq!(out, "Szia, Aurela!\n");
}

/// 3.5: atomok, ennes-minta, when, cond, pipe – szivárgás nélkül
#[test]
fn elixir() {
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", "examples/elixir.aur"])
        .env("AURELA_DEBUG_ARC", "1")
        .output()
        .unwrap();
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{}", stderr);
    assert_eq!(
        String::from_utf8_lossy(&out.stdout),
        "alma: van (12 db)\nkörte: kevés (3 db)\nszilva: elfogyott\ndinnye: nincs ilyen termék\n\
         kesz\n[:olcso, :kozepes, :draga]\ntrue\n{:olcso: 2, :kozepes: 1, :draga: 1}\n[\"laptop\"]\n[3, 4, 45, 3500]\n"
    );
    assert!(stderr.contains("élő objektumok: 0"), "{}", stderr);
}

/// 3.5: C++-szerű async(f, …), get, wait, wait_for, halasztott indítás – szivárgás nélkül
#[test]
fn hagyomanyos_async() {
    for szalak in ["1", "4"] {
        let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
            .args(["run", "examples/hagyomanyos_async.aur"])
            .env("AURELA_DEBUG_ARC", "1")
            .env("AURELA_SZALAK", szalak)
            .output()
            .unwrap();
        let stderr = String::from_utf8_lossy(&out.stderr);
        assert_eq!(out.status.code(), Some(0), "{}", stderr);
        assert_eq!(
            String::from_utf8_lossy(&out.stdout),
            "[75025, 121393, 196418, 317811]\nfalse\n5\nfalse\ntrue\n30\n144\n"
        );
        assert!(stderr.contains("élő objektumok: 0"), "{}", stderr);
    }
}

/// 3.6: par_map / par_filter / par_reduce – 1 és 4 szálon azonos eredmény, szivárgás nélkül
#[test]
fn parhuzamos() {
    for szalak in ["1", "4"] {
        let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
            .args(["run", "examples/parhuzamos.aur"])
            .env("AURELA_DEBUG_ARC", "1")
            .env("AURELA_SZALAK", szalak)
            .output()
            .unwrap();
        let stderr = String::from_utf8_lossy(&out.stderr);
        assert_eq!(out.status.code(), Some(0), "{}", stderr);
        assert_eq!(
            String::from_utf8_lossy(&out.stdout),
            "1823797\n15515\n6057\n59999\n114155548\n\
             [\"t6999\", \"t13999\", \"t20999\", \"t27999\", \"t34999\", \"t41999\", \"t48999\", \"t55999\"]\n"
        );
        assert!(stderr.contains("élő objektumok: 0"), "{}", stderr);
    }
}

#[test]
fn atiranyitas() {
    let (out, err, code) = run_example("atiranyitas");
    assert_eq!(code, 0, "{}", err);
    assert_eq!(err, "", "a 2> után semmi sem mehet a hibakimenetre");
    assert_eq!(
        out,
        "Ez már a terminálon jelenik meg.\n\
         == jelentes.txt\nRésztvevők\n----------\n1. Anna\n2. Béla\n3. Cecília\nÖsszesen: 3 fő\n\
         == naplo.txt\n[napló] indulás\n[napló] a jelentés elkészült\nkülső program: kész\n\
         == nagy.txt\nRÉSZTVEVŐK\n----------\n1. ANNA\n2. BÉLA\n3. CECÍLIA\nÖSSZESEN: 3 FŐ\n"
    );
}

#[test]
fn fib() {
    let (out, err, code) = run_example("fib");
    assert_eq!(code, 0, "{}", err);
    assert_eq!(out, "0\n1\n1\n2\n3\n5\n8\n13\n21\n34\n");
}

#[test]
fn fizzbuzz() {
    let (out, err, code) = run_example("fizzbuzz");
    assert_eq!(code, 0, "{}", err);
    let lines: Vec<&str> = out.lines().collect();
    assert_eq!(lines.len(), 15);
    assert_eq!(lines[2], "Fizz");
    assert_eq!(lines[4], "Buzz");
    assert_eq!(lines[14], "FizzBuzz");
    assert_eq!(lines[6], "7");
}

#[test]
fn logika() {
    let (out, err, code) = run_example("logika");
    assert_eq!(code, 0, "{}", err);
    assert_eq!(out, "2\n3\n5\n7\n11\n13\n17\n19\n23\n29\n-3\ntrue\n");
}

#[test]
fn tipusok() {
    let (out, err, code) = run_example("tipusok");
    assert_eq!(code, 0, "{}", err);
    assert_eq!(
        out,
        "1.41421356237309\n4.0\n3.5\n3\n1500.0\ntrue\nfalse\nSzia!\nHello!\n1\n"
    );
}

#[test]
fn error_message_has_position() {
    let dir = std::env::temp_dir().join(format!("aurela-test-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let file = dir.join("hibas.aur");
    std::fs::write(&file, "fn main()\n    x = 1\n  y = 2\n").unwrap();
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", file.to_str().unwrap()])
        .output()
        .unwrap();
    let _ = std::fs::remove_dir_all(&dir);
    let err = String::from_utf8_lossy(&out.stderr);
    assert_ne!(out.status.code(), Some(0));
    assert!(err.contains("hibas.aur:3:3: hiba:"), "{}", err);
}

#[test]
fn modulok() {
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", "examples/modulok/main.aur"])
        .output()
        .unwrap();
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert_eq!(out.status.code(), Some(0), "{}", String::from_utf8_lossy(&out.stderr));
    let lines: Vec<&str> = stdout.lines().filter(|l| !l.starts_with("---")).collect();
    assert_eq!(
        lines,
        vec![
            "1.41421356237309",
            "2.25",
            "3.14159265358979",
            "3",
            "1",
            "1000",
            "5.0",
            "3.14159265358979"
        ]
    );
}

/// Ideiglenes projekt több fájllal; visszaadja az `aurela run main.aur` stderr-jét.
fn run_project(name: &str, files: &[(&str, &str)]) -> String {
    let dir = std::env::temp_dir().join(format!("aurela-{}-{}", name, std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    for (path, src) in files {
        let p = dir.join(path);
        std::fs::create_dir_all(p.parent().unwrap()).unwrap();
        std::fs::write(p, src).unwrap();
    }
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", dir.join("main.aur").to_str().unwrap()])
        .output()
        .unwrap();
    let _ = std::fs::remove_dir_all(&dir);
    assert_ne!(out.status.code(), Some(0));
    String::from_utf8_lossy(&out.stderr).into_owned()
}

#[test]
fn circular_import_is_error() {
    let err = run_project(
        "kor",
        &[
            ("main.aur", "use a\nfn main()\n    a.f()\n"),
            ("a.aur", "use b\npub fn f()\n    b.g()\n"),
            ("b.aur", "use a\npub fn g()\n    return\n"),
        ],
    );
    assert!(err.contains("b.aur:1:1: hiba: körkörös import: main -> a -> b -> a"), "{}", err);
}

#[test]
fn missing_module_is_error() {
    let err = run_project("hiany", &[("main.aur", "use geo.nincs\nfn main()\n    return\n")]);
    assert!(err.contains("main.aur:1:1: hiba: nem található a(z) 'geo.nincs' modul"), "{}", err);
}

#[test]
fn error_in_imported_module_names_its_file() {
    let err = run_project(
        "hibasmodul",
        &[
            ("main.aur", "use geo.alak\nfn main()\n    geo_x := alak.f()\n"),
            ("geo/alak.aur", "pub fn f() -> int\n    return 1.5\n"),
        ],
    );
    assert!(err.contains("alak.aur:2:12: hiba: típushiba"), "{}", err);
}

#[test]
fn adatok_without_leaks() {
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", "examples/adatok.aur"])
        .env("AURELA_DEBUG_ARC", "1")
        .output()
        .unwrap();
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{}", stderr);
    let expected = "\
Pont(x: 1.0, y: 2.0)
Pont(x: 11.0, y: 2.0)
1.0
99.0
[1, 2, 3]
[1, 2, 3, 4]
10
4
3
Pont(x: 0.0, y: 0.0)
Pont(x: -1.0, y: 0.0)
8.0
Pont(x: 0.0, y: 0.0)
Szia, négyzet!
1
x = 1.0, lista: [1, 2, 3]
true
[\"Anna\", \"Béla\"]
[[1, 2], [3]]
true
false
";
    assert_eq!(stdout, expected);
    // minden objektum felszabadult (nincs szivárgás)
    assert!(stderr.contains("élő objektumok: 0"), "{}", stderr);
}

#[test]
fn runtime_index_error() {
    let dir = std::env::temp_dir().join(format!("aurela-oob-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let file = dir.join("main.aur");
    std::fs::write(&file, "use io\nfn main()\n    xs := [1, 2, 3]\n    io.print(xs[5])\n").unwrap();
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", file.to_str().unwrap()])
        .output()
        .unwrap();
    let _ = std::fs::remove_dir_all(&dir);
    assert_eq!(out.status.code(), Some(1));
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(err.contains("futásidejű hiba (4. sor): index a határon kívül: 5"), "{}", err);
}

#[test]
fn fuggvenyek_without_leaks() {
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", "examples/fuggvenyek.aur"])
        .env("AURELA_DEBUG_ARC", "1")
        .output()
        .unwrap();
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{}", stderr);
    let expected = "\
42
42
15
50
101
[1, 4, 9, 16, 25, 36]
[2, 4, 6]
21
[8, 10, 12]
[\"#1\", \"#2\", \"#3\", \"#4\", \"#5\", \"#6\"]
elem 3 osztható 3-mal
elem 6 osztható 3-mal
kör: 0
kör: 1
15
negatív
megnyomta: Anna
[20, 30, 9]
Gomb(felirat: \"OK\", kattintas: <fn>)
";
    assert_eq!(stdout, expected);
    assert!(stderr.contains("élő objektumok: 0"), "{}", stderr);
}

#[test]
fn async_tasks_threads_and_timers() {
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", "examples/async.aur"])
        .env("AURELA_DEBUG_ARC", "1")
        .output()
        .unwrap();
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{}", stderr);
    let expected = "\
a kész
b kész
true
[832040, 1346269, 2178309, 3524578]
8
50 ms eltelt
20
true
false
80000
";
    assert_eq!(stdout, expected);
    assert!(stderr.contains("élő objektumok: 0"), "{}", stderr);
}

#[test]
fn deadlock_is_detected() {
    let dir = std::env::temp_dir().join(format!("aurela-holtpont-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let file = dir.join("main.aur");
    let src = "use io (print)\nfeladat: [Task[int]] = []\nasync fn a() -> int\n    t := feladat[0]\n    return await t\nfn main()\n    feladat.push(a())\n    print(await feladat[0])\n";
    std::fs::write(&file, src).unwrap();
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", file.to_str().unwrap()])
        .output()
        .unwrap();
    let _ = std::fs::remove_dir_all(&dir);
    assert_eq!(out.status.code(), Some(1));
    assert!(String::from_utf8_lossy(&out.stderr).contains("holtpont"));
}

/// Példaprogram futtatása szivárgásfigyeléssel; visszaadja a kimenetet.
fn run_checked(path: &str) -> String {
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", path])
        .env("AURELA_DEBUG_ARC", "1")
        .output()
        .unwrap();
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{}", stderr);
    assert!(stderr.contains("élő objektumok: 0"), "{}", stderr);
    String::from_utf8_lossy(&out.stdout).into_owned()
}

#[test]
fn hibakezeles() {
    let expected = "\
ok(8080)
hiba(\"nem egész szám: \\\"abc\\\"\")
hiba(\"érvénytelen port: 70000\")
442
ok(Beallitas(nev: \"szerver\", port: 8080))
hiba(\"túl kevés sor\")
hiba: negatív
ok(3.5)
10
kihagyva: nem egész szám: \"kettő\"
30
nem olvasható a fájl: /nin
0
";
    assert_eq!(run_checked("examples/hibakezeles.aur"), expected);
}

#[test]
fn szabvany() {
    let out = run_checked("examples/szabvany.aur");
    let lines: Vec<&str> = out.lines().collect();
    assert_eq!(lines[0], "22");
    assert_eq!(lines[1], "31");
    assert_eq!(lines[4], "ÁRVÍZTŰRŐ TÜKÖRFÚRÓGÉP");
    assert_eq!(lines[7], "[\"Árvíztűrő\", \"tükörfúrógép\"]");
    assert!(out.contains("[3, 42, 8, 1]\nx-y-z\n4.0\n1024.0\n7\n1.5\n3.0\n3.14159265358979\n"));
}

#[test]
fn szotar() {
    let expected = "\
{\"Anna\": 32, \"Béla\": 42, \"Cecil\": 25}
42
3
false
-1
[\"Anna\", \"Béla\", \"Cecil\"]
[\"Anna\", \"Cecil\"]
false
Anna: 32
Béla: 42
Cecil: 25
{\"a\": 3, \"kutya\": 1, \"és\": 2, \"macska\": 1, \"hal\": 1}
{\"A\": [\"Anna\"], \"Á\": [\"Ábel\"], \"B\": [\"Béla\", \"Bori\"], \"C\": [\"Cili\"]}
Diak(nev: \"Anna\", jegyek: [5, 4, 5])
[14]
23416728348467685
79
";
    assert_eq!(run_checked("examples/szotar.aur"), expected);
}

/// A GPU-s példa: ugyanazt kell adnia GPU-val és nélküle (AURELA_GPU=0 → CPU-szálak).
#[test]
fn gpu_map_reduce_same_on_gpu_and_cpu() {
    let expected = "\
[10, 13, 16, 19, 22]
négyzetösszeg: 333338333350000
leghosszabb Collatz-sorozat: 350
[true, false, true, false]
40.0
1999000.0
";
    assert_eq!(run_checked("examples/gpu.aur"), expected);
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", "examples/gpu.aur"])
        .env("AURELA_GPU", "0")
        .output()
        .unwrap();
    assert_eq!(String::from_utf8_lossy(&out.stdout), expected);
}

/// A bitfordító: argumentumok, bináris fájl-I/O; kétszer futtatva visszaadja az eredetit.
#[test]
fn bitfordito_roundtrip() {
    let dir = std::env::temp_dir().join(format!("aurela-bitfordito-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let exe = dir.join("bitfordito");
    let st = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["build", "examples/bitfordito.aur", "-o", exe.to_str().unwrap()])
        .status()
        .unwrap();
    assert!(st.success());
    let original: Vec<u8> = (0..=255u8).cycle().take(5000).collect();
    let (a, b, c) = (dir.join("a.bin"), dir.join("b.bin"), dir.join("c.bin"));
    std::fs::write(&a, &original).unwrap();
    let run = |from: &std::path::Path, to: &std::path::Path| {
        Command::new(&exe).args([from.to_str().unwrap(), to.to_str().unwrap()]).output().unwrap()
    };
    let out = run(&a, &b);
    assert_eq!(out.status.code(), Some(0), "{}", String::from_utf8_lossy(&out.stderr));
    let inverted = std::fs::read(&b).unwrap();
    assert_eq!(inverted, original.iter().map(|x| !x).collect::<Vec<u8>>());
    run(&b, &c);
    assert_eq!(std::fs::read(&c).unwrap(), original);
    let missing = run(&dir.join("nincs"), &c);
    assert_eq!(missing.status.code(), Some(1));
    let usage = Command::new(&exe).output().unwrap();
    assert_eq!(usage.status.code(), Some(2));
    let _ = std::fs::remove_dir_all(&dir);
}

/// A bit modul: az eredmények egy független (Python) referenciával egyeztetve készültek;
/// GPU-val és nélküle is ugyanazt kell adnia.
#[test]
fn bit_modul() {
    let expected = "\
10110110
00000110
10111111
01001001
-1
001011011000
22
15
-4
0
-1
10110101
11010110
true
true
5
64
true
false
false
10110111
00110110
10110010
31
true
185
hiba(\"nem kettes számrendszerű szám (legfeljebb 64 bit): \\\"12\\\"\")
271
true
[90, 82, 74, 66]
0
";
    assert_eq!(run_checked("examples/bitek.aur"), expected);
    let out = Command::new(env!("CARGO_BIN_EXE_aurela"))
        .args(["run", "examples/bitek.aur"])
        .env("AURELA_GPU", "0")
        .output()
        .unwrap();
    assert_eq!(String::from_utf8_lossy(&out.stdout), expected);
}
