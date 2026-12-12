use std::fmt;

/// Forráskódbeli pozíció (1-től számozott sor és oszlop).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Pos {
    pub line: usize,
    pub col: usize,
}

impl Pos {
    pub fn new(line: usize, col: usize) -> Self {
        Pos { line, col }
    }
}

/// Fordítási hiba pozícióval és üzenettel.
#[derive(Debug, Clone, PartialEq)]
pub struct CompileError {
    pub pos: Pos,
    pub msg: String,
    /// a modul (sorszáma), ha nem az, amelyikben az ellenőrzés éppen jár (pl. egy generikus
    /// függvény példányosításakor a sablon modulja)
    pub modul: Option<usize>,
}

impl CompileError {
    pub fn new(pos: Pos, msg: impl Into<String>) -> Self {
        CompileError { pos, msg: msg.into(), modul: None }
    }

    pub fn modulban(mut self, modul: usize) -> Self {
        if self.modul.is_none() {
            self.modul = Some(modul);
        }
        self
    }

    /// Ember számára olvasható hibaüzenet: `fajl.aur:sor:oszlop: hiba: ...`,
    /// alatta a hibás sor és egy jelölő a hiba helyén.
    pub fn render(&self, file: &str, src: &str) -> String {
        self.render_as("hiba", file, src)
    }

    /// Mint a `render`, de megadható a jelzés fajtája (`hiba`, `figyelmeztetés`).
    pub fn render_as(&self, kind: &str, file: &str, src: &str) -> String {
        let mut out = format!("{}:{}:{}: {}: {}", file, self.pos.line, self.pos.col, kind, self.msg);
        if let Some(line) = src.lines().nth(self.pos.line.saturating_sub(1)) {
            let gutter = format!("{} | ", self.pos.line);
            out.push('\n');
            out.push_str(&gutter);
            out.push_str(line);
            out.push('\n');
            out.push_str(&" ".repeat(gutter.chars().count() + self.pos.col.saturating_sub(1)));
            out.push('^');
        }
        out
    }
}

impl fmt::Display for CompileError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}:{}: {}", self.pos.line, self.pos.col, self.msg)
    }
}

pub type Result<T> = std::result::Result<T, CompileError>;
