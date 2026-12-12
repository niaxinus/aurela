//! Nyelvi szerver (`aurela lsp`): Language Server Protocol a szabványos be- és kimeneten.
//!
//! - diagnosztika: a fordító (betöltő + típusellenőrző) első hibája a megnyitott, még nem
//!   mentett szövegre is (megnyitáskor, módosításkor, mentéskor)
//! - dokumentumszimbólumok: függvények, rekordok, felsorolt típusok, konstansok, modulváltozók
//! - definíció: a név (vagy `modul.nev`) definíciója a fájlban vagy az importált modulban
//! - súgó (hover): az aláírás és a fölötte álló dokumentációs megjegyzés
//! - formázás: az `aurela fmt` formázója
//!
//! A pozíciók karakterben értendők (a BMP-n kívüli karaktereknél az oszlop eltérhet).

use std::collections::HashMap;
use std::io::{BufRead, Read, Write};
use std::path::{Path, PathBuf};

use crate::ast::Item;
use crate::{doksi, formazo, lexer, loader, parser, typeck};

// ---- egy kis JSON ----

#[derive(Debug, Clone, PartialEq)]
pub enum Json {
    Null,
    Bool(bool),
    Szam(f64),
    Szoveg(String),
    Lista(Vec<Json>),
    Obj(Vec<(String, Json)>),
}

impl Json {
    fn get(&self, k: &str) -> &Json {
        static NULL: Json = Json::Null;
        match self {
            Json::Obj(v) => v.iter().find(|(n, _)| n == k).map(|(_, x)| x).unwrap_or(&NULL),
            _ => &NULL,
        }
    }
    fn str(&self) -> &str {
        match self {
            Json::Szoveg(s) => s,
            _ => "",
        }
    }
    fn num(&self) -> i64 {
        match self {
            Json::Szam(x) => *x as i64,
            _ => 0,
        }
    }
    fn ki(&self, s: &mut String) {
        match self {
            Json::Null => s.push_str("null"),
            Json::Bool(b) => s.push_str(if *b { "true" } else { "false" }),
            Json::Szam(x) => {
                if x.fract() == 0.0 && x.abs() < 1e15 {
                    s.push_str(&(*x as i64).to_string())
                } else {
                    s.push_str(&x.to_string())
                }
            }
            Json::Szoveg(t) => {
                s.push('"');
                for c in t.chars() {
                    match c {
                        '"' => s.push_str("\\\""),
                        '\\' => s.push_str("\\\\"),
                        '\n' => s.push_str("\\n"),
                        '\r' => s.push_str("\\r"),
                        '\t' => s.push_str("\\t"),
                        c if (c as u32) < 0x20 => s.push_str(&format!("\\u{:04x}", c as u32)),
                        c => s.push(c),
                    }
                }
                s.push('"');
            }
            Json::Lista(v) => {
                s.push('[');
                for (i, x) in v.iter().enumerate() {
                    if i > 0 {
                        s.push(',');
                    }
                    x.ki(s);
                }
                s.push(']');
            }
            Json::Obj(v) => {
                s.push('{');
                for (i, (k, x)) in v.iter().enumerate() {
                    if i > 0 {
                        s.push(',');
                    }
                    Json::Szoveg(k.clone()).ki(s);
                    s.push(':');
                    x.ki(s);
                }
                s.push('}');
            }
        }
    }
}

struct Elemzo<'a> {
    b: &'a [u8],
    i: usize,
}

impl Elemzo<'_> {
    fn ures(&mut self) {
        while self.i < self.b.len() && (self.b[self.i] as char).is_ascii_whitespace() {
            self.i += 1;
        }
    }
    fn ertek(&mut self) -> Option<Json> {
        self.ures();
        let c = *self.b.get(self.i)?;
        match c {
            b'{' => {
                self.i += 1;
                let mut v = Vec::new();
                loop {
                    self.ures();
                    if self.b.get(self.i) == Some(&b'}') {
                        self.i += 1;
                        return Some(Json::Obj(v));
                    }
                    let Json::Szoveg(k) = self.ertek()? else { return None };
                    self.ures();
                    if self.b.get(self.i) != Some(&b':') {
                        return None;
                    }
                    self.i += 1;
                    let x = self.ertek()?;
                    v.push((k, x));
                    self.ures();
                    match self.b.get(self.i)? {
                        b',' => self.i += 1,
                        b'}' => {}
                        _ => return None,
                    }
                }
            }
            b'[' => {
                self.i += 1;
                let mut v = Vec::new();
                loop {
                    self.ures();
                    if self.b.get(self.i) == Some(&b']') {
                        self.i += 1;
                        return Some(Json::Lista(v));
                    }
                    v.push(self.ertek()?);
                    self.ures();
                    match self.b.get(self.i)? {
                        b',' => self.i += 1,
                        b']' => {}
                        _ => return None,
                    }
                }
            }
            b'"' => {
                self.i += 1;
                let mut s: Vec<u8> = Vec::new();
                while self.i < self.b.len() && self.b[self.i] != b'"' {
                    if self.b[self.i] == b'\\' {
                        self.i += 1;
                        match *self.b.get(self.i)? {
                            b'n' => s.push(b'\n'),
                            b't' => s.push(b'\t'),
                            b'r' => s.push(b'\r'),
                            b'b' => s.push(8),
                            b'f' => s.push(12),
                            b'u' => {
                                let h = std::str::from_utf8(self.b.get(self.i + 1..self.i + 5)?).ok()?;
                                let mut k = u32::from_str_radix(h, 16).ok()?;
                                self.i += 4;
                                if (0xD800..0xDC00).contains(&k) && self.b.get(self.i + 1..self.i + 3) == Some(b"\\u") {
                                    let h2 = std::str::from_utf8(self.b.get(self.i + 3..self.i + 7)?).ok()?;
                                    let k2 = u32::from_str_radix(h2, 16).ok()?;
                                    k = 0x10000 + (k - 0xD800) * 1024 + (k2 - 0xDC00);
                                    self.i += 6;
                                }
                                let mut buf = [0u8; 4];
                                s.extend_from_slice(char::from_u32(k).unwrap_or('?').encode_utf8(&mut buf).as_bytes());
                            }
                            c => s.push(c),
                        }
                    } else {
                        s.push(self.b[self.i]);
                    }
                    self.i += 1;
                }
                self.i += 1;
                Some(Json::Szoveg(String::from_utf8_lossy(&s).into_owned()))
            }
            b't' if self.b[self.i..].starts_with(b"true") => {
                self.i += 4;
                Some(Json::Bool(true))
            }
            b'f' if self.b[self.i..].starts_with(b"false") => {
                self.i += 5;
                Some(Json::Bool(false))
            }
            b'n' if self.b[self.i..].starts_with(b"null") => {
                self.i += 4;
                Some(Json::Null)
            }
            _ => {
                let kezd = self.i;
                while self.i < self.b.len() && matches!(self.b[self.i], b'-' | b'+' | b'.' | b'e' | b'E' | b'0'..=b'9') {
                    self.i += 1;
                }
                std::str::from_utf8(&self.b[kezd..self.i]).ok()?.parse().ok().map(Json::Szam)
            }
        }
    }
}

pub fn elemez(s: &str) -> Option<Json> {
    Elemzo { b: s.as_bytes(), i: 0 }.ertek()
}

fn obj(v: Vec<(&str, Json)>) -> Json {
    Json::Obj(v.into_iter().map(|(k, x)| (k.to_string(), x)).collect())
}
fn sz(s: &str) -> Json {
    Json::Szoveg(s.to_string())
}
fn n(x: usize) -> Json {
    Json::Szam(x as f64)
}

fn tartomany(sor: usize, oszlop: usize, sor2: usize, oszlop2: usize) -> Json {
    obj(vec![
        ("start", obj(vec![("line", n(sor)), ("character", n(oszlop))])),
        ("end", obj(vec![("line", n(sor2)), ("character", n(oszlop2))])),
    ])
}

// ---- a protokoll ----

fn uri_ut(uri: &str) -> PathBuf {
    let s = uri.strip_prefix("file://").unwrap_or(uri);
    // %XX dekódolás
    let b = s.as_bytes();
    let mut ki = Vec::new();
    let mut i = 0;
    while i < b.len() {
        if b[i] == b'%' && i + 2 < b.len() {
            if let Ok(v) = u8::from_str_radix(std::str::from_utf8(&b[i + 1..i + 3]).unwrap_or("zz"), 16) {
                ki.push(v);
                i += 3;
                continue;
            }
        }
        ki.push(b[i]);
        i += 1;
    }
    PathBuf::from(String::from_utf8_lossy(&ki).into_owned())
}

fn ut_uri(ut: &Path) -> String {
    let mut ki = String::from("file://");
    for b in ut.to_string_lossy().bytes() {
        if b.is_ascii_alphanumeric() || b"/-_.~".contains(&b) {
            ki.push(b as char);
        } else {
            ki.push_str(&format!("%{:02X}", b));
        }
    }
    ki
}

struct Szerver {
    dokumentumok: HashMap<String, String>,
    ki: std::io::Stdout,
}

impl Szerver {
    fn kuld(&mut self, uzenet: Json) {
        let mut s = String::new();
        uzenet.ki(&mut s);
        let _ = write!(self.ki, "Content-Length: {}\r\n\r\n{}", s.len(), s);
        let _ = self.ki.flush();
    }

    fn valasz(&mut self, id: &Json, eredmeny: Json) {
        self.kuld(obj(vec![("jsonrpc", sz("2.0")), ("id", id.clone()), ("result", eredmeny)]));
    }

    /// A fordító első hibája diagnosztikaként (vagy üres lista).
    fn diagnosztika(&mut self, uri: &str) {
        let ut = uri_ut(uri);
        let szoveg = self.dokumentumok.get(uri).cloned().unwrap_or_default();
        let kulcs = std::fs::canonicalize(&ut).unwrap_or(ut.clone());
        let mut felulirt = HashMap::new();
        felulirt.insert(kulcs, szoveg);
        let hiba = match loader::load_with(&ut, felulirt) {
            Err(e) => Some(e),
            Ok(modulok) => {
                // a belépő nélküli modulnál (könyvtármodul) a main hiánya nem hiba
                typeck::check_cel(&modulok, false).err().map(|e| modulok[e.module].render_error(&e.err))
            }
        };
        let mut diag = Vec::new();
        if let Some(h) = hiba {
            let elso = h.lines().next().unwrap_or("");
            // „fájl:sor:oszlop: hiba: üzenet”
            let reszek: Vec<&str> = elso.splitn(4, ':').collect();
            let (fajl, sor, oszlop, uzenet) = if reszek.len() == 4 {
                (
                    reszek[0],
                    reszek[1].parse::<usize>().unwrap_or(1),
                    reszek[2].parse::<usize>().unwrap_or(1),
                    reszek[3].trim().trim_start_matches("hiba:").trim().to_string(),
                )
            } else {
                ("", 1, 1, elso.to_string())
            };
            let sajat = Path::new(fajl).file_name() == ut.file_name();
            let (s, o, u) = if sajat { (sor - 1, oszlop - 1, uzenet) } else { (0, 0, format!("{}: {}", elso, "")) };
            diag.push(obj(vec![
                ("range", tartomany(s, o, s, o + 1)),
                ("severity", n(1)),
                ("source", sz("aurela")),
                ("message", sz(u.trim_end_matches(": "))),
            ]));
        }
        self.kuld(obj(vec![
            ("jsonrpc", sz("2.0")),
            ("method", sz("textDocument/publishDiagnostics")),
            ("params", obj(vec![("uri", sz(uri)), ("diagnostics", Json::Lista(diag))])),
        ]));
    }

    fn szoveg(&self, uri: &str) -> String {
        self.dokumentumok.get(uri).cloned().unwrap_or_else(|| std::fs::read_to_string(uri_ut(uri)).unwrap_or_default())
    }
}

/// A forrás modulszintű elemei: (név, LSP-fajta, sor 1-től, oszlop 1-től).
fn elemek(src: &str) -> Vec<(String, usize, usize, usize)> {
    let Ok(t) = lexer::lex(src) else { return Vec::new() };
    let Ok(m) = parser::parse_src(t, src) else { return Vec::new() };
    let mut ki = Vec::new();
    for item in &m.items {
        match item {
            Item::Function(f) => ki.push((f.name.clone(), 12, f.pos.line, f.pos.col)),
            Item::Record(r) => ki.push((r.name.clone(), 23, r.pos.line, r.pos.col)),
            Item::Enum(e) => ki.push((e.name.clone(), 10, e.pos.line, e.pos.col)),
            Item::Const(c) => ki.push((c.name.clone(), 14, c.pos.line, c.pos.col)),
            Item::Global(g) => ki.push((g.name.clone(), 13, g.pos.line, g.pos.col)),
            Item::Extern(x) => ki.push((x.name.clone(), 12, x.pos.line, x.pos.col)),
            Item::Test(t) => ki.push((format!("test \"{}\"", t.name), 12, t.pos.line, t.pos.col)),
            Item::Init(t) => ki.push(("init".to_string(), 12, t.pos.line, t.pos.col)),
        }
    }
    ki
}

/// A kurzor alatti név és (ha `modul.nev` alakú) a minősítő.
fn nev_a_kurzornal(src: &str, sor: usize, oszlop: usize) -> Option<(Option<String>, String)> {
    let s: Vec<char> = src.lines().nth(sor)?.chars().collect();
    let betu = |c: char| c.is_alphanumeric() || c == '_';
    let mut a = oszlop.min(s.len());
    while a > 0 && betu(s[a - 1]) {
        a -= 1;
    }
    let mut b = oszlop.min(s.len());
    while b < s.len() && betu(s[b]) {
        b += 1;
    }
    if a == b {
        return None;
    }
    let nev: String = s[a..b].iter().collect();
    let mut minosito = None;
    if a > 1 && s[a - 1] == '.' {
        let mut k = a - 1;
        while k > 0 && betu(s[k - 1]) {
            k -= 1;
        }
        minosito = Some(s[k..a - 1].iter().collect());
    }
    Some((minosito, nev))
}

/// A modul fájlja a `use` sor alapján (a keresési utakon).
fn modul_fajl(src: &str, fajl: &Path, alias: &str) -> Option<PathBuf> {
    let t = lexer::lex(src).ok()?;
    let m = parser::parse_src(t, src).ok()?;
    let u = m.uses.iter().find(|u| u.local_name() == alias || u.names.iter().any(|(n, _)| n == alias))?;
    for alap in loader::keresesi_utak(fajl) {
        let mut p = alap.clone();
        for t in &u.path {
            p.push(t);
        }
        p.set_extension("aur");
        if p.is_file() {
            return Some(p);
        }
    }
    None
}

/// A név definíciója: (fájl, sor 1-től, oszlop 1-től).
fn definicio(src: &str, fajl: &Path, minosito: Option<&str>, nev: &str) -> Option<(PathBuf, usize, usize)> {
    let (cel_src, cel_fajl) = match minosito {
        Some(m) => {
            let f = modul_fajl(src, fajl, m)?;
            (std::fs::read_to_string(&f).ok()?, f)
        }
        None => (src.to_string(), fajl.to_path_buf()),
    };
    if let Some((_, _, s, o)) = elemek(&cel_src).into_iter().find(|(n, ..)| n == nev) {
        return Some((cel_fajl, s, o));
    }
    // előtag nélkül importált név: use modul (nev)
    if minosito.is_none() {
        let f = modul_fajl(src, fajl, nev).filter(|_| true)?;
        let s2 = std::fs::read_to_string(&f).ok()?;
        let (_, _, s, o) = elemek(&s2).into_iter().find(|(n, ..)| n == nev)?;
        return Some((f, s, o));
    }
    None
}

pub fn futtat() -> i32 {
    let mut be = std::io::stdin().lock();
    let mut sz_ = Szerver { dokumentumok: HashMap::new(), ki: std::io::stdout() };
    loop {
        // fejléc: Content-Length
        let mut hossz = 0usize;
        loop {
            let mut sor = String::new();
            if be.read_line(&mut sor).unwrap_or(0) == 0 {
                return 0;
            }
            let t = sor.trim();
            if t.is_empty() {
                break;
            }
            if let Some(v) = t.strip_prefix("Content-Length:") {
                hossz = v.trim().parse().unwrap_or(0);
            }
        }
        let mut buf = vec![0u8; hossz];
        if be.read_exact(&mut buf).is_err() {
            return 0;
        }
        let Some(u) = elemez(&String::from_utf8_lossy(&buf)) else { continue };
        let modszer = u.get("method").str().to_string();
        let id = u.get("id").clone();
        let p = u.get("params");
        match modszer.as_str() {
            "initialize" => sz_.valasz(
                &id,
                obj(vec![
                    (
                        "capabilities",
                        obj(vec![
                            ("textDocumentSync", n(1)),
                            ("documentSymbolProvider", Json::Bool(true)),
                            ("definitionProvider", Json::Bool(true)),
                            ("hoverProvider", Json::Bool(true)),
                            ("documentFormattingProvider", Json::Bool(true)),
                        ]),
                    ),
                    ("serverInfo", obj(vec![("name", sz("aurela")), ("version", sz(env!("CARGO_PKG_VERSION")))])),
                ]),
            ),
            "shutdown" => sz_.valasz(&id, Json::Null),
            "exit" => return 0,
            "textDocument/didOpen" => {
                let d = p.get("textDocument");
                let uri = d.get("uri").str().to_string();
                sz_.dokumentumok.insert(uri.clone(), d.get("text").str().to_string());
                sz_.diagnosztika(&uri);
            }
            "textDocument/didChange" => {
                let uri = p.get("textDocument").get("uri").str().to_string();
                if let Json::Lista(v) = p.get("contentChanges") {
                    if let Some(utolso) = v.last() {
                        sz_.dokumentumok.insert(uri.clone(), utolso.get("text").str().to_string());
                    }
                }
                sz_.diagnosztika(&uri);
            }
            "textDocument/didSave" => {
                let uri = p.get("textDocument").get("uri").str().to_string();
                sz_.diagnosztika(&uri);
            }
            "textDocument/didClose" => {
                let uri = p.get("textDocument").get("uri").str().to_string();
                sz_.dokumentumok.remove(&uri);
            }
            "textDocument/documentSymbol" => {
                let uri = p.get("textDocument").get("uri").str().to_string();
                let src = sz_.szoveg(&uri);
                let v = elemek(&src)
                    .into_iter()
                    .map(|(nev, fajta, s, o)| {
                        let r = tartomany(s - 1, o - 1, s - 1, o - 1 + nev.chars().count());
                        obj(vec![("name", sz(&nev)), ("kind", n(fajta)), ("range", r.clone()), ("selectionRange", r)])
                    })
                    .collect();
                sz_.valasz(&id, Json::Lista(v));
            }
            "textDocument/definition" | "textDocument/hover" => {
                let uri = p.get("textDocument").get("uri").str().to_string();
                let src = sz_.szoveg(&uri);
                let (sor, oszlop) = (p.get("position").get("line").num() as usize, p.get("position").get("character").num() as usize);
                let fajl = uri_ut(&uri);
                let talalat = nev_a_kurzornal(&src, sor, oszlop)
                    .and_then(|(m, nev)| definicio(&src, &fajl, m.as_deref(), &nev).map(|d| (nev, d)));
                let ered = match talalat {
                    None => Json::Null,
                    Some((nev, (f, s, o))) if modszer == "textDocument/definition" => obj(vec![
                        ("uri", sz(&ut_uri(&std::fs::canonicalize(&f).unwrap_or(f)))),
                        ("range", tartomany(s - 1, o - 1, s - 1, o - 1 + nev.chars().count())),
                    ]),
                    Some((_, (f, s, _))) => {
                        let cel = if f == fajl { src.clone() } else { std::fs::read_to_string(&f).unwrap_or_default() };
                        let sorok: Vec<&str> = cel.lines().collect();
                        let alair = sorok.get(s - 1).map(|x| x.trim()).unwrap_or("");
                        let leiras = doksi::megjegyzes_folotte(&sorok, s);
                        let md = format!("```aurela\n{}\n```\n{}", alair, leiras);
                        obj(vec![("contents", obj(vec![("kind", sz("markdown")), ("value", sz(&md))]))])
                    }
                };
                sz_.valasz(&id, ered);
            }
            "textDocument/formatting" => {
                let uri = p.get("textDocument").get("uri").str().to_string();
                let src = sz_.szoveg(&uri);
                let ered = match formazo::formaz(&src) {
                    Ok(uj) if uj != src => {
                        let sorok = src.lines().count() + 1;
                        Json::Lista(vec![obj(vec![("range", tartomany(0, 0, sorok, 0)), ("newText", sz(&uj))])])
                    }
                    Ok(_) => Json::Lista(Vec::new()),
                    Err(_) => Json::Null,
                };
                sz_.valasz(&id, ered);
            }
            _ => {
                // ismeretlen kérés: üres válasz (értesítésre nem jár válasz)
                if id != Json::Null {
                    sz_.valasz(&id, Json::Null);
                }
            }
        }
    }
}
