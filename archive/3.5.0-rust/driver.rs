//! A fordítási folyamat összefogása: forrás → IR → natív bináris (nxcc-vel vagy clang-gal).

use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

use crate::{codegen, loader, typeck};

/// A belépő fájl és az általa importált modulok lefordítása LLVM IR szöveggé.
/// Hiba esetén a kész, formázott üzenetet adja vissza.
pub fn compile_to_ir(entry: &Path) -> Result<String, String> {
    let modules = loader::load(entry)?;
    compile_modules(&modules, entry)
}

/// A már betöltött modulok (függőségi sorrendben, a belépő az utolsó) lefordítása LLVM IR-ré.
pub fn compile_modules(modules: &[loader::SourceModule], entry: &Path) -> Result<String, String> {
    let program = typeck::check(modules)
        .map_err(|e| modules[e.module].render_error(&e.err))?;
    let name = entry.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let generated = codegen::generate(&program, &name);
    let mut ir = generated.cpu;
    if let Some(gpu_ir) = generated.gpu {
        let spirv = compile_spirv(&gpu_ir)?;
        ir.push_str(&embed_spirv(&spirv));
    }
    if !program.bpf_programok.is_empty() {
        let obj = compile_bpf(&crate::bpf::emit(&program))?;
        let o = crate::bpf::objektum(&obj, program.bpf_programok.len())?;
        ir.push_str(&crate::bpf::tabla_ir(&program, &o));
    }
    Ok(ir)
}

/// `aurela build --cel bpf`: csak a BPF-programok objektuma (ELF; programonként egy `aurela/<n>`
/// szekció, a mapek `aur.map.<n>` külső szimbólumok) és a BPF-re szánt LLVM IR.
pub fn compile_bpf_objektum(entry: &Path) -> Result<(Vec<u8>, String), String> {
    let modules = loader::load(entry)?;
    let program = typeck::check_cel(&modules, false).map_err(|e| modules[e.module].render_error(&e.err))?;
    if program.bpf_programok.is_empty() {
        return Err("nincs BPF-program (@bpf(\"…\") jelölésű függvény) a forrásban".into());
    }
    let ir = crate::bpf::emit(&program);
    let obj = compile_bpf(&ir)?;
    // az objektum szerkezetének ellenőrzése (ugyanaz, amit a beágyazás is elvár)
    crate::bpf::objektum(&obj, program.bpf_programok.len())?;
    Ok((obj, ir))
}

/// A BPF-modul (LLVM IR) fordítása BPF-objektummá (ELF) a clang BPF-hátterével.
/// A v3 utasításkészlet (Linux 5.1+): 32 bites ugrások, de előjeles osztás nélkül.
fn compile_bpf(ir: &str) -> Result<Vec<u8>, String> {
    let dir = temp_dir()?;
    let ll = dir.join(format!("bpf-{}.ll", std::process::id()));
    let obj = dir.join(format!("bpf-{}.o", std::process::id()));
    fs::write(&ll, ir).map_err(|e| format!("nem írható: {}: {}", ll.display(), e))?;
    let cc = Hatter::detect().spirv_cc();
    let output = Command::new(&cc)
        .args(["--target=bpf", "-mcpu=v3", "-O2", "-g", "-c", "-x", "ir"])
        .arg(&ll)
        .arg("-o")
        .arg(&obj)
        .output()
        .map_err(|e| format!("nem indítható a(z) '{}': {}", cc, e))?;
    let result = if output.status.success() {
        fs::read(&obj).map_err(|e| format!("nem olvasható: {}: {}", obj.display(), e))
    } else {
        Err(format!(
            "a BPF-kód fordítása nem sikerült (ez a fordító hibája, kérlek jelezd):\n{}",
            String::from_utf8_lossy(&output.stderr)
        ))
    };
    match std::env::var_os("AURELA_BPF_IR") {
        // hibakereséshez: AURELA_BPF_IR=<könyvtár> megtartja az IR-t és az objektumot
        Some(hova) => {
            let _ = fs::copy(&ll, Path::new(&hova).join("bpf.ll"));
            let _ = fs::copy(&obj, Path::new(&hova).join("bpf.o"));
        }
        None => {}
    }
    let _ = fs::remove_file(&ll);
    let _ = fs::remove_file(&obj);
    result
}

/// A GPU-modul (LLVM IR) fordítása SPIR-V binárissá a clang SPIR-V backendjével.
fn compile_spirv(ir: &str) -> Result<Vec<u8>, String> {
    let dir = temp_dir()?;
    let ll = dir.join(format!("gpu-{}.ll", std::process::id()));
    let spv = dir.join(format!("gpu-{}.spv", std::process::id()));
    fs::write(&ll, ir).map_err(|e| format!("nem írható: {}: {}", ll.display(), e))?;
    let cc = Hatter::detect().spirv_cc();
    let output = Command::new(&cc)
        .args(["--target=spirv64-unknown-unknown", "-O2", "-c", "-x", "ir"])
        .arg(&ll)
        .arg("-o")
        .arg(&spv)
        .output()
        .map_err(|e| format!("nem indítható a(z) '{}': {}", cc, e))?;
    let result = if output.status.success() {
        fs::read(&spv).map_err(|e| format!("nem olvasható: {}: {}", spv.display(), e))
    } else {
        Err(format!(
            "a GPU-kód (SPIR-V) fordítása nem sikerült (ez a fordító hibája, kérlek jelezd):\n{}",
            String::from_utf8_lossy(&output.stderr)
        ))
    };
    // hibakereséshez: AURELA_GPU_IR=<könyvtár> megtartja a GPU-ra szánt IR-t
    if let Some(hova) = std::env::var_os("AURELA_GPU_IR") {
        let _ = fs::copy(&ll, Path::new(&hova).join("gpu.ll"));
    }
    let _ = fs::remove_file(&ll);
    let _ = fs::remove_file(&spv);
    result
}

/// A SPIR-V bináris beágyazása a CPU-modulba.
fn embed_spirv(spirv: &[u8]) -> String {
    let mut bytes = String::with_capacity(spirv.len() * 3);
    for b in spirv {
        bytes.push_str(&format!("\\{:02X}", b));
    }
    format!(
        "\n@aur.gpu.spirv = private constant [{n} x i8] c\"{bytes}\"\n@aur.gpu.spirv.len = private constant i64 {n}\n",
        n = spirv.len()
    )
}

/// A futtatókörnyezet forrása rétegenként, a fordítóba ágyazva. A mag és az async réteg minden
/// programba bekerül; az io és a gpu csak akkor, ha a generált kód hív belőle függvényt.
const RUNTIME_H: &str = include_str!("../runtime/aurela_rt.h");
const RUNTIME_RETEGEK: &[(&str, &str, &[&str])] = &[
    ("mag.c", include_str!("../runtime/mag.c"), &[]),
    ("async.c", include_str!("../runtime/async.c"), &[]),
    ("io.c", include_str!("../runtime/io.c"), &["@aur_io_", "@aur_fajl_", "@aur_rendszer_", "@aur_terminal_"]),
    ("gpu.c", include_str!("../runtime/gpu.c"), &["@aur_gpu_"]),
    ("par.c", include_str!("../runtime/par.c"), &["@aur_par_"]),
    ("memoria.c", include_str!("../runtime/memoria.c"), &["@aur_memoria_"]),
    ("bpf.c", include_str!("../runtime/bpf.c"), &["@aur_bpf_"]),
    ("halo.c", include_str!("../runtime/halo.c"), &["@aur_halo_"]),
];

/// A programhoz szükséges rétegek: a mindig kellők, és amelyeknek egy függvényét a kód hívja
/// (a `declare` sorok nem számítanak, azok minden programban ott vannak).
fn runtime_retegek(ir: &str) -> Vec<(&'static str, &'static str)> {
    let hivott = |elotag: &str| ir.lines().any(|l| !l.starts_with("declare") && l.contains(elotag));
    RUNTIME_RETEGEK
        .iter()
        .filter(|(_, _, jelek)| jelek.is_empty() || jelek.iter().any(|j| hivott(j)))
        .map(|(nev, forras, _)| (*nev, *forras))
        .collect()
}

/// Optimalizálási profil (az nxcc profiljaival azonos nevek és jelentés).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Profil {
    /// -O2, biztonságos alap
    Safe,
    /// -O3, a gépre hangolva, ThinLTO (alapértelmezett)
    Max,
    /// max + -ffast-math (a lebegőpontos eredmények eltérhetnek)
    Fast,
    /// -Oz, a lehető legkisebb bináris
    Size,
    /// -O0, hibakeresési adatok, AddressSanitizer + UBSan
    Debug,
}

impl Profil {
    pub fn parse(s: &str) -> Result<Profil, String> {
        Ok(match s {
            "safe" | "biztonsagos" => Profil::Safe,
            "max" => Profil::Max,
            "fast" | "gyors" => Profil::Fast,
            "size" | "kicsi" => Profil::Size,
            "debug" | "hibakereses" => Profil::Debug,
            _ => {
                return Err(format!(
                    "ismeretlen profil: '{}' (lehet: safe, max, fast, size, debug)",
                    s
                ))
            }
        })
    }

    pub fn name(self) -> &'static str {
        match self {
            Profil::Safe => "safe",
            Profil::Max => "max",
            Profil::Fast => "fast",
            Profil::Size => "size",
            Profil::Debug => "debug",
        }
    }
}

/// A natív fordítás beállításai.
#[derive(Clone, Debug)]
pub struct Beallitas {
    pub profil: Profil,
    /// általános x86-64 szint a pontos CPU helyett (más gépen is fut)
    pub hordozhato: bool,
    /// visszafejtés elleni védelem: None | "on" | "max"
    pub vedett: Option<String>,
    /// statikus, musl libc-vel szerkesztett bináris (megosztott könyvtár nélkül fut)
    pub statikus: bool,
}

impl Default for Beallitas {
    fn default() -> Self {
        let profil = std::env::var("AURELA_PROFIL")
            .ok()
            .and_then(|p| Profil::parse(&p).ok())
            .unwrap_or(Profil::Max);
        Beallitas { profil, hordozhato: false, vedett: None, statikus: false }
    }
}

/// A natív kódot előállító fordító.
#[derive(Clone, Debug)]
pub enum Hatter {
    /// az nxcc hardverre hangolt fordító (ő választja a flag-eket)
    Nxcc(String),
    /// sima clang, az nxcc mintájára összeállított flag-ekkel
    Clang(String),
}

impl Hatter {
    /// `AURELA_CC`, ha meg van adva; különben az nxcc, ha van a PATH-ban; különben clang.
    pub fn detect() -> Hatter {
        if let Ok(cc) = std::env::var("AURELA_CC") {
            let is_nxcc = Path::new(&cc)
                .file_name()
                .map(|n| n.to_string_lossy().starts_with("nxcc"))
                .unwrap_or(false);
            return if is_nxcc { Hatter::Nxcc(cc) } else { Hatter::Clang(cc) };
        }
        if in_path("nxcc") {
            Hatter::Nxcc("nxcc".into())
        } else {
            Hatter::Clang("clang".into())
        }
    }

    pub fn describe(&self) -> String {
        match self {
            Hatter::Nxcc(cc) => format!("nxcc ({})", cc),
            Hatter::Clang(cc) => format!("{} (beépített, nxcc-mintájú flag-ek)", cc),
        }
    }

    /// A SPIR-V-hez mindig clang kell (az nxcc a CPU-ra hangol).
    fn spirv_cc(&self) -> String {
        match self {
            Hatter::Clang(cc) => cc.clone(),
            Hatter::Nxcc(_) => "clang".into(),
        }
    }
}

fn in_path(prog: &str) -> bool {
    std::env::var_os("PATH")
        .map(|paths| std::env::split_paths(&paths).any(|d| d.join(prog).is_file()))
        .unwrap_or(false)
}

/// Az nxcc profiljainak megfelelő clang-flag-ek (ha az nxcc nincs telepítve).
fn clang_flags(b: &Beallitas) -> Vec<String> {
    let mut f: Vec<&str> = Vec::new();
    let x86 = cfg!(target_arch = "x86_64");
    if b.hordozhato {
        if x86 {
            f.extend(["-march=x86-64-v2", "-mtune=generic"]);
        }
    } else {
        f.extend(["-march=native", "-mtune=native"]);
    }
    let lto = in_path("ld.lld");
    match b.profil {
        Profil::Safe => f.push("-O2"),
        Profil::Max | Profil::Fast => {
            f.extend(["-O3", "-fno-plt", "-fno-semantic-interposition"]);
            f.extend(["-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections"]);
            if b.profil == Profil::Fast {
                f.push("-ffast-math");
            }
            if lto {
                f.extend(["-flto=thin", "-fuse-ld=lld", "-Wl,-O2"]);
            }
        }
        Profil::Size => {
            f.extend(["-Oz", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections", "-s"]);
            if lto {
                f.extend(["-flto=thin", "-fuse-ld=lld"]);
            }
        }
        Profil::Debug => {
            f.extend(["-O0", "-g3", "-fno-omit-frame-pointer", "-fsanitize=address,undefined"]);
        }
    }
    if b.vedett.is_some() && b.profil != Profil::Debug {
        f.extend(["-s", "-fvisibility=hidden", "-Wl,--build-id=none"]);
    }
    f.into_iter().map(String::from).collect()
}

/// Az extern deklarációk könyvtárai (a generált IR `; aurela-konyvtar: név` soraiból): `-l<név>`.
fn kulso_konyvtarak(ir: &str) -> Vec<String> {
    ir.lines()
        .take_while(|l| l.starts_with(';'))
        .filter_map(|l| l.strip_prefix("; aurela-konyvtar: "))
        .map(|k| format!("-l{}", k.trim()))
        .collect()
}

fn kulso_konyvtarak_ir(ll_path: &Path) -> Vec<String> {
    kulso_konyvtarak(&fs::read_to_string(ll_path).unwrap_or_default())
}

/// A statikus fordítás eszköze.
enum StatikusCc {
    /// clang-szerű fordító, amely az LLVM IR-t is érti (`musl-clang`, vagy az `AURELA_STATIKUS_CC`)
    Kozvetlen(String),
    /// `musl-gcc`: a gcc nem ért LLVM IR-t, ezért az IR-ből előbb a clang készít tárgykódot
    MuslGcc(String),
}

/// `AURELA_STATIKUS_CC`, ha meg van adva; különben `musl-clang`, majd `musl-gcc` a PATH-ból.
fn statikus_cc() -> Result<StatikusCc, String> {
    if let Ok(cc) = std::env::var("AURELA_STATIKUS_CC") {
        if !cc.trim().is_empty() {
            // a gcc-alapú fordító nem ért LLVM IR-t: ahhoz a clang kell előbb
            let gcc = Path::new(&cc)
                .file_name()
                .map(|n| n.to_string_lossy().ends_with("gcc"))
                .unwrap_or(false);
            return Ok(if gcc { StatikusCc::MuslGcc(cc) } else { StatikusCc::Kozvetlen(cc) });
        }
    }
    if in_path("musl-clang") {
        Ok(StatikusCc::Kozvetlen("musl-clang".into()))
    } else if in_path("musl-gcc") {
        Ok(StatikusCc::MuslGcc("musl-gcc".into()))
    } else {
        Err("a '--statikus' fordításhoz a musl libc kell, de sem a 'musl-clang', sem a 'musl-gcc' \
             nincs telepítve (a disztribúció 'musl' csomagja tartalmazza); más statikus \
             fordító az AURELA_STATIKUS_CC környezeti változóval adható meg"
            .into())
    }
}

/// A statikus fordítás flag-jei: optimalizálás a profil szerint, LTO és nxcc nélkül.
fn statikus_flags(b: &Beallitas, gcc: bool) -> Result<Vec<String>, String> {
    let mut f: Vec<&str> = Vec::new();
    match b.profil {
        Profil::Safe => f.push("-O2"),
        Profil::Max => f.push("-O3"),
        Profil::Fast => f.extend(["-O3", "-ffast-math"]),
        Profil::Size => f.push(if gcc { "-Os" } else { "-Oz" }),
        Profil::Debug => {
            return Err("a '--statikus' nem használható a debug profillal (az AddressSanitizer \
                        megosztott könyvtárat igényel)"
                .into())
        }
    }
    if b.hordozhato {
        if cfg!(target_arch = "x86_64") {
            f.extend(["-march=x86-64-v2", "-mtune=generic"]);
        }
    } else {
        f.extend(["-march=native", "-mtune=native"]);
    }
    f.extend(["-ffunction-sections", "-fdata-sections"]);
    Ok(f.into_iter().map(String::from).collect())
}

/// Egy fordítóparancs futtatása; hibánál a fordító kimenetével.
/// Önálló mód (kísérleti, `--cel onallo`): a program libc nélkül, csak a mag réteggel és a
/// `runtime/onallo.c`-vel (belépési pont, rendszerhívások, foglaló, kiírás) szerkesztve.
/// Ami más réteget vagy libc-t igényelne, a szerkesztő feloldatlan szimbólumaként jelenik meg:
/// ebből a hibaüzenet a nyelvi képességet nevezi meg.
pub fn link_onallo(ir: &str, ll_path: &Path, out: &Path) -> Result<(), String> {
    if !kulso_konyvtarak(ir).is_empty() {
        return Err("önálló módban (--cel onallo) nem használható C-könyvtár (extern)".into());
    }
    let work = temp_dir()?;
    let eredmeny = (|| {
        let ir_fajl = |nev: &str, tartalom: &str| {
            let ut = work.join(nev);
            fs::write(&ut, tartalom).map_err(|e| format!("nem írható: {}: {}", ut.display(), e))?;
            Ok::<PathBuf, String>(ut)
        };
        ir_fajl("aurela_rt.h", RUNTIME_H)?;
        let mag = ir_fajl("mag.c", RUNTIME_RETEGEK[0].1)?;
        let onallo = ir_fajl("onallo.c", include_str!("../runtime/onallo.c"))?;
        fs::write(ll_path, ir).map_err(|e| format!("nem írható: {}: {}", ll_path.display(), e))?;
        let cc = Hatter::detect().spirv_cc();
        let ki = Command::new(&cc)
            .args(["-O2", "-static", "-nostdlib", "-fno-pic", "-no-pie", "-fno-stack-protector"])
            // egy szál van: a szálhoz kötött változó (TLS) sima statikus lesz
            .args(["-D__thread=", "-DAUR_ONALLO", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections"])
            .args(["-Wno-override-module", "-w", "-s"])
            .arg(ll_path)
            .arg(&mag)
            .arg(&onallo)
            .arg("-o")
            .arg(out)
            .current_dir(&work)
            .output()
            .map_err(|e| format!("nem indítható a(z) '{}': {}", cc, e))?;
        if ki.status.success() {
            return Ok(());
        }
        let szoveg = String::from_utf8_lossy(&ki.stderr).into_owned();
        // GNU ld: undefined reference to `x'; lld: undefined symbol: x
        let mut hianyzo: Vec<String> = Vec::new();
        for sor in szoveg.lines() {
            let nev = sor
                .split_once("undefined reference to `")
                .map(|(_, r)| r.trim_end_matches('\''))
                .or_else(|| sor.split_once("undefined symbol: ").map(|(_, r)| r.trim()));
            if let Some(n) = nev {
                let k = onallo_kepesseg(n);
                if !hianyzo.contains(&k) {
                    hianyzo.push(k);
                }
            }
        }
        if hianyzo.is_empty() {
            return Err(format!("a(z) '{}' hibával leállt (ez a fordító hibája, kérlek jelezd):\n{}", cc, szoveg));
        }
        Err(format!(
            "önálló módban (--cel onallo, kísérleti) nem használható: {}\n  (elérhető: a mag – szám, szöveg, lista, szótár, rekord, felsorolt típus, hibakezelés – és az io.print)",
            hianyzo.join("; ")
        ))
    })();
    let _ = fs::remove_dir_all(&work);
    eredmeny
}

/// A hiányzó szimbólum nyelvi neve (az önálló mód hibaüzenetéhez).
fn onallo_kepesseg(sym: &str) -> String {
    let elotagok: &[(&str, &str)] = &[
        ("aur_task_", "async (async fn, await, feladat)"),
        ("aur_await", "async (async fn, await, feladat)"),
        ("aur_spawn", "async (async fn, await, feladat)"),
        ("aur_ido_", "az ido modul"),
        ("aur_csatorna", "csatorna"),
        ("aur_fajl_", "a fajl modul"),
        ("aur_io_", "az io modul (az io.print-en kívül)"),
        ("aur_rendszer_", "a rendszer modul"),
        ("aur_terminal_", "a terminal modul"),
        ("aur_halo_", "a halo modul"),
        ("aur_gpu_", "a gpu modul"),
        ("aur_bpf_", "a bpf modul"),
        ("aur_memoria_", "a memoria modul"),
    ];
    if let Some((_, nev)) = elotagok.iter().find(|(e, _)| sym.starts_with(e)) {
        return nev.to_string();
    }
    match sym {
        "sin" | "cos" | "tan" | "log" | "exp" | "pow" => "math.sin, cos, tan, ln, exp, hatvany (nincs libm)".into(),
        _ => format!("'{}'", sym),
    }
}

fn futtat_cc(cmd: &mut Command, cc_name: &str) -> Result<(), String> {
    let output = cmd.output().map_err(|e| {
        format!("nem indítható a(z) '{}' (telepítve van a clang / nxcc?): {}", cc_name, e)
    })?;
    if !output.status.success() {
        let kimenet = format!("{}{}", String::from_utf8_lossy(&output.stdout), String::from_utf8_lossy(&output.stderr));
        // egy extern "x" könyvtár hiányzik: ez nem a fordító hibája (GNU ld és lld szövege)
        let hiany = ["cannot find -l", "unable to find library -l"]
            .iter()
            .find_map(|minta| kimenet.find(minta).map(|p| p + minta.len()));
        if let Some(p) = hiany {
            let nev: String = kimenet[p..].chars().take_while(|c| !c.is_whitespace() && *c != ':').collect();
            return Err(format!(
                "a(z) '{}' C-könyvtár nem található a szerkesztéshez (extern \"{}\"): telepítsd a fejlesztői csomagját; \
                 --statikus fordításhoz a musl-lal fordított statikus változata (lib{}.a) kell",
                nev, nev, nev
            ));
        }
        return Err(format!(
            "a(z) '{}' hibával leállt (ez a fordító hibája, kérlek jelezd):\n{}{}",
            cc_name,
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr)
        ));
    }
    Ok(())
}

/// Statikus bináris: a futtatókörnyezet saját kontextusváltóval fordul (a musl-ben nincs
/// ucontext), a szerkesztés `-static`.
fn link_statikus(ll_path: &Path, rt_paths: &[PathBuf], tmp_out: &Path, work: &Path, b: &Beallitas) -> Result<(), String> {
    statikus_flags(b, false)?; // a profil ellenőrzése, mielőtt fordítót keresünk
    let cc = statikus_cc()?;
    let (cc_name, gcc) = match &cc {
        StatikusCc::Kozvetlen(c) => (c.clone(), false),
        StatikusCc::MuslGcc(c) => (c.clone(), true),
    };
    let mut program: PathBuf = ll_path.to_path_buf();
    if gcc {
        // az IR-ből tárgykód: ez nem függ a libc-től
        let obj = work.join("program.o");
        let clang = Hatter::detect().spirv_cc();
        let mut c = Command::new(&clang);
        c.args(statikus_flags(b, false)?)
            .args(["-Wno-override-module", "-c"])
            .arg(ll_path)
            .arg("-o")
            .arg(&obj)
            .current_dir(work);
        futtat_cc(&mut c, &clang)?;
        program = obj;
    }
    let mut cmd = Command::new(&cc_name);
    cmd.args(statikus_flags(b, gcc)?)
        .args(["-static", "-pthread", "-DAUR_STATIKUS", "-DAUR_SAJAT_KONTEXTUS", "-Wl,--gc-sections"]);
    if !gcc {
        cmd.arg("-Wno-override-module");
    }
    if b.vedett.is_some() || b.profil == Profil::Size {
        cmd.arg("-s");
    }
    cmd.arg(&program).args(rt_paths).args(kulso_konyvtarak_ir(ll_path)).arg("-lm").arg("-o").arg(tmp_out).current_dir(work);
    futtat_cc(&mut cmd, &cc_name)
}

/// Az IR-t a `ll_path` fájlba írja, majd a futtatókörnyezettel együtt natív binárissá
/// fordítja – az nxcc-vel, vagy annak hiányában clang-gal az nxcc mintájára.
/// `--profil fast` = -ffast-math: az .ll bemenetnél a fordító kapcsolója nem hat a már meglévő
/// utasításokra, ezért a `fast` jelzőt maguk a lebegőpontos műveletek kapják. Ettől lesz FMA
/// (a `contract` egymagában nem elég – kipróbálva), és szabad az átrendezés; a NaN / végtelen
/// is feltételezhetően nem fordul elő (mint a C/C++ -ffast-math-nál). A többi profil bitre
/// pontos és processzorfüggetlen marad (FMA nélküli gépen is ugyanaz az eredmény).
fn fp_osszevonas(ir: &str) -> String {
    let mut ki = ir.to_string();
    for op in ["fmul", "fadd", "fsub", "fdiv"] {
        ki = ki.replace(&format!(" = {op} double "), &format!(" = {op} fast double "));
    }
    ki
}

pub fn link(ir: &str, ll_path: &Path, out: &Path, b: &Beallitas) -> Result<(), String> {
    let osszevont;
    let ir = if b.profil == Profil::Fast {
        osszevont = fp_osszevonas(ir);
        osszevont.as_str()
    } else {
        ir
    };
    fs::write(ll_path, ir)
        .map_err(|e| format!("nem írható: {}: {}", ll_path.display(), e))?;
    // külön munkakönyvtár: az nxcc ide teszi a köztes fájljait (.nxcc/), és innen
    // másoljuk a kész binárist a helyére
    let ll_path = &fs::canonicalize(ll_path).unwrap_or_else(|_| ll_path.to_path_buf());
    let work = std::env::temp_dir().join(format!("aurela-link-{}", std::process::id()));
    fs::create_dir_all(&work).map_err(|e| format!("nem hozható létre: {}: {}", work.display(), e))?;
    let tmp_out = work.join("program");
    let result = (|| {
        let ir_fajl = |nev: &str, tartalom: &str| {
            let ut = work.join(nev);
            fs::write(&ut, tartalom).map_err(|e| format!("nem írható: {}: {}", ut.display(), e))?;
            Ok::<PathBuf, String>(ut)
        };
        ir_fajl("aurela_rt.h", RUNTIME_H)?;
        let mut rt_paths = Vec::new();
        for (nev, forras) in runtime_retegek(ir) {
            rt_paths.push(ir_fajl(nev, forras)?);
        }
        if b.statikus {
            link_statikus(ll_path, &rt_paths, &tmp_out, &work, b)?;
        } else {
            let hatter = Hatter::detect();
            let mut cmd;
            match &hatter {
                Hatter::Nxcc(cc) => {
                    cmd = Command::new(cc);
                    cmd.arg(format!("--nx-profile={}", b.profil.name()));
                    if b.hordozhato {
                        cmd.arg("--nx-portable");
                    }
                    if let Some(level) = &b.vedett {
                        cmd.arg(format!("--nx-harden={}", level));
                    }
                }
                Hatter::Clang(cc) => {
                    cmd = Command::new(cc);
                    cmd.args(clang_flags(b));
                }
            }
            // a kiterjesztés (.ll / .c) mondja meg a fájl nyelvét
            cmd.args(["-pthread", "-Wno-override-module"])
                .arg(ll_path)
                .args(&rt_paths)
                .arg("-lm")
                .arg("-o")
                .arg(&tmp_out)
                .current_dir(&work);
            let cc_name = match &hatter {
                Hatter::Nxcc(cc) | Hatter::Clang(cc) => cc.clone(),
            };
            cmd.args(kulso_konyvtarak(ir));
            futtat_cc(&mut cmd, &cc_name)?;
        }
        if fs::rename(&tmp_out, out).is_err() {
            fs::copy(&tmp_out, out)
                .map_err(|e| format!("nem írható: {}: {}", out.display(), e))?;
        }
        Ok(())
    })();
    let _ = fs::remove_dir_all(&work);
    result
}

/// Ideiglenes könyvtár egy futtatáshoz (`aurela run`).
pub fn temp_dir() -> Result<PathBuf, String> {
    let dir = std::env::temp_dir().join(format!("aurela-{}", std::process::id()));
    fs::create_dir_all(&dir).map_err(|e| format!("nem hozható létre: {}: {}", dir.display(), e))?;
    Ok(dir)
}
