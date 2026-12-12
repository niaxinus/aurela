//! Modulbetöltő: a belépő fájlból kiindulva betölti az összes importált modult.
//!
//! - egy fájl = egy modul; `use geo.vektor` → `<gyökér>/geo/vektor.aur`,
//!   ahol a gyökér a belépő fájl könyvtára
//! - az `io` beépített modul, nincs mögötte fájl
//! - körkörös import nem megengedett
//! - az eredmény függőségi sorrendben van: minden modul a függőségei után jön,
//!   a belépő modul az utolsó

use std::collections::HashMap;
use std::fs;
use std::path::{Path, PathBuf};

use crate::ast;
use crate::error::CompileError;
use crate::token::{Token, TokenKind};
use crate::{lexer, parser};

/// Beépített modulok, amelyekhez nem tartozik fájl.
pub const BUILTIN_MODULES: &[&str] = &["io", "ido", "fajl", "math", "gpu", "bit", "rendszer", "terminal", "memoria", "bpf", "halo"];

pub const ENTRY_MODULE: &str = "main";

pub struct SourceModule {
    /// Pontokkal elválasztott modulnév, pl. `geo.vektor`; a belépő modulé `main`.
    pub name: String,
    pub file: PathBuf,
    pub src: String,
    pub ast: ast::Module,
}

impl SourceModule {
    pub fn render_error(&self, err: &CompileError) -> String {
        err.render(&self.file.display().to_string(), &self.src)
    }
}

pub fn load(entry: &Path) -> Result<Vec<SourceModule>, String> {
    let root = entry.parent().map(Path::to_path_buf).unwrap_or_default();
    load_from(entry, &root)
}

/// Mint a `load`, de a modulok gyökere megadható (az `aurela teszt <könyvtár>` így egy
/// alkönyvtárban lévő fájlt is belépő modulként tud fordítani).
/// Mint a `load`, de egyes fájlok szövege a lemez helyett a megadott (pl. a szerkesztőben még
/// nem mentett) szöveg (a kulcs a fájl kanonikus útja).
pub fn load_with(entry: &Path, felulirt: HashMap<PathBuf, String>) -> Result<Vec<SourceModule>, String> {
    let root = entry.parent().map(Path::to_path_buf).unwrap_or_default();
    FELULIRT.with(|f| *f.borrow_mut() = felulirt);
    let r = load_from(entry, &root);
    FELULIRT.with(|f| f.borrow_mut().clear());
    r
}

thread_local! {
    static FELULIRT: std::cell::RefCell<HashMap<PathBuf, String>> = std::cell::RefCell::new(HashMap::new());
}

fn forras_olvas(file: &Path) -> std::io::Result<String> {
    let kulcs = fs::canonicalize(file).unwrap_or_else(|_| file.to_path_buf());
    if let Some(s) = FELULIRT.with(|f| f.borrow().get(&kulcs).cloned()) {
        return Ok(s);
    }
    fs::read_to_string(file)
}

pub fn load_from(entry: &Path, root: &Path) -> Result<Vec<SourceModule>, String> {
    let root = root.to_path_buf();
    let mut utak = vec![root.clone()];
    utak.extend(projekt_utak(&root)?);
    if let Some(env) = std::env::var_os("AURELA_UT") {
        utak.extend(std::env::split_paths(&env).filter(|p| !p.as_os_str().is_empty()));
    }
    let belepo = fs::canonicalize(entry).unwrap_or_else(|_| entry.to_path_buf());
    let mut loader = Loader { utak, belepo, modules: Vec::new(), state: HashMap::new(), stack: Vec::new() };
    loader.visit(ENTRY_MODULE.to_string(), entry.to_path_buf(), None)?;
    Ok(loader.modules)
}

enum State {
    InProgress,
    Done,
}

/// Önálló program-e a fájl (`module main` deklaráció): ilyen nem fedhet el beépített modult
/// (pl. az examples/gpu.aur a `use gpu`-t író többi példa mellett).
fn program_e(p: &Path) -> bool {
    fs::read_to_string(p)
        .map(|src| src.lines().any(|l| l.trim_start_matches("unsafe ").trim() == "module main"))
        .unwrap_or(false)
}

/// Az `aurela.toml` a belépő fájl könyvtárában vagy egy szülőkönyvtárában. A fordító ma ebből a
/// modulok további keresési útjait olvassa (`utak = ["../konyvtar", …]`, a fájlhoz képest).
/// A modulok keresési útjai egy fájlhoz: a könyvtára, az aurela.toml utai, az AURELA_UT.
pub fn keresesi_utak(fajl: &Path) -> Vec<PathBuf> {
    let root = fajl.parent().map(Path::to_path_buf).unwrap_or_default();
    let mut utak = vec![root.clone()];
    utak.extend(projekt_utak(&root).unwrap_or_default());
    if let Some(env) = std::env::var_os("AURELA_UT") {
        utak.extend(std::env::split_paths(&env).filter(|p| !p.as_os_str().is_empty()));
    }
    utak
}

fn projekt_utak(root: &Path) -> Result<Vec<PathBuf>, String> {
    crate::fuggoseg::keresesi_utak(root, false)
}

struct Loader {
    /// a modulok keresési útjai: a belépő fájl könyvtára, az aurela.toml utai, az AURELA_UT
    utak: Vec<PathBuf>,
    /// a belépő fájl (kanonikus út): ez nem fedhet el beépített modult (pl. examples/gpu.aur)
    belepo: PathBuf,
    modules: Vec<SourceModule>,
    /// kanonikus fájlútvonal → állapot (körkörös import felismeréséhez)
    state: HashMap<PathBuf, State>,
    /// a betöltés alatt álló modulok neve (a körkörös import hibaüzenetéhez)
    stack: Vec<String>,
}

/// Az importáló modul és a `use` sor, ahonnan a betöltés indult (hibaüzenethez).
type Origin<'a> = (&'a SourceModule, &'a ast::Use);

impl Loader {
    fn visit(&mut self, name: String, file: PathBuf, origin: Option<Origin>) -> Result<(), String> {
        let at_origin = |msg: String| match origin {
            Some((m, u)) => m.render_error(&CompileError::new(u.pos, msg)),
            None => msg,
        };

        let src = forras_olvas(&file).map_err(|e| {
            at_origin(match origin {
                Some(_) if e.kind() == std::io::ErrorKind::NotFound => format!(
                    "nem található a(z) '{}' modul (keresve: {})",
                    name,
                    file.display()
                ),
                Some(_) => format!("nem olvasható a(z) '{}' modul: {}: {}", name, file.display(), e),
                None => format!("nem olvasható a fájl: {}: {}", file.display(), e),
            })
        })?;
        let key = fs::canonicalize(&file).unwrap_or_else(|_| file.clone());
        match self.state.get(&key) {
            Some(State::Done) => return Ok(()),
            Some(State::InProgress) => {
                let mut cycle = self.stack.clone();
                cycle.push(name.clone());
                return Err(at_origin(format!("körkörös import: {}", cycle.join(" -> "))));
            }
            None => {}
        }
        self.state.insert(key.clone(), State::InProgress);
        self.stack.push(name.clone());

        let file_name = file.display().to_string();
        let parsed = lexer::lex(&src).and_then(|t| {
            warn_future_keywords(&t, &file_name, &src);
            parser::parse_src(t, &src)
        });
        let module = SourceModule {
            name: name.clone(),
            file,
            ast: match parsed {
                Ok(ast) => ast,
                Err(e) => return Err(e.render(&file_name, &src)),
            },
            src,
        };

        check_decl(&module)?;

        for u in &module.ast.uses {
            let dotted = u.path.join(".");
            // a beépített modul nevét egy saját modul (fájl) elfedi: a 2.0-s programok saját
            // `halo` modulja így továbbra is az övék
            let sajat_van = self.utak.iter().any(|alap| {
                let mut p = alap.clone();
                p.push(&u.path[0]);
                p.set_extension("aur");
                p.is_file() && fs::canonicalize(&p).map(|k| k != self.belepo).unwrap_or(true) && !program_e(&p)
            });
            if u.path.len() == 1 && BUILTIN_MODULES.contains(&u.path[0].as_str()) && !sajat_van {
                continue;
            }
            if BUILTIN_MODULES.contains(&u.path[0].as_str()) && !sajat_van {
                return Err(module.render_error(&CompileError::new(
                    u.pos,
                    format!("ismeretlen modul: '{}'", dotted),
                )));
            }
            // az első út, ahol a modul fájlja létezik (ha egyikben sem, a hiba az elsőt nevezi meg)
            let jelolt = |alap: &PathBuf| {
                let mut path = alap.clone();
                for part in &u.path {
                    path.push(part);
                }
                path.set_extension("aur");
                path
            };
            let path = self.utak.iter().map(jelolt).find(|p| p.is_file()).unwrap_or_else(|| jelolt(&self.utak[0]));
            self.visit(dotted, path, Some((&module, u)))?;
        }

        self.stack.pop();
        self.state.insert(key, State::Done);
        self.modules.push(module);
        Ok(())
    }
}

/// A 3.0 későbbi lépéseiben kulcsszóvá váló nevek: aki ma azonosítóként használja őket,
/// figyelmeztetést kap (fájlonként és nevenként egyszer), a program ettől még lefordul.
const FUTURE_KEYWORDS: &[&str] = &[];

fn warn_future_keywords(tokens: &[Token], file: &str, src: &str) {
    let mut seen: Vec<&str> = Vec::new();
    for t in tokens {
        let TokenKind::Ident(name) = &t.kind else { continue };
        let Some(kw) = FUTURE_KEYWORDS.iter().find(|k| **k == name.as_str()) else { continue };
        if seen.contains(kw) {
            continue;
        }
        seen.push(kw);
        let w = CompileError::new(
            t.pos,
            format!("a(z) '{}' az Aurela 3.0-ban kulcsszó lesz; érdemes már most átnevezni", kw),
        );
        eprintln!("{}", w.render_as("figyelmeztetés", file, src));
    }
}

/// A `module név` sor, ha van, egyezzen a fájl nevével (a belépő fájlnál `main` is lehet).
fn check_decl(m: &SourceModule) -> Result<(), String> {
    let Some((decl, pos)) = &m.ast.decl else { return Ok(()) };
    let stem = m.file.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default();
    let is_entry = m.name == ENTRY_MODULE;
    if *decl == stem || (is_entry && decl == ENTRY_MODULE) {
        return Ok(());
    }
    let expected = if is_entry {
        format!("'{}' vagy '{}'", ENTRY_MODULE, stem)
    } else {
        format!("'{}'", stem)
    };
    Err(m.render_error(&CompileError::new(
        *pos,
        format!("a modul neve a fájlnévből adódik: itt {} lehet, nem '{}'", expected, decl),
    )))
}
