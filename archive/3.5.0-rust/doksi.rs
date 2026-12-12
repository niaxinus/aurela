//! Dokumentáció-generátor (`aurela doksi <fájl | könyvtár>`): a modulok nyilvános felületének
//! leírása Markdownban. A forrás megjegyzéseiből dolgozik:
//! - a modul leírása: a fájl eleji megjegyzésblokk (a `module` / `use` sorok előtt);
//! - egy elem leírása: a közvetlenül fölötte álló megjegyzéssorok (a `@bpf(…)` jelölésen át);
//! - a rekord- és változatmezők a sorvégi megjegyzésükkel.
//! Csak a `pub` elemek kerülnek bele (függvény, rekord, felsorolt típus, konstans).

use std::fmt::Write as _;
use std::path::Path;

use crate::ast::Item;
use crate::{lexer, parser};

/// Az `n`. sor (1-től) fölötti összefüggő megjegyzéssorok szövege (a `#` és egy szóköz nélkül).
pub fn megjegyzes_folotte(sorok: &[&str], n: usize) -> String {
    let mut i = n.saturating_sub(1); // az elem sorának indexe
    let mut ki: Vec<String> = Vec::new();
    while i > 0 {
        let s = sorok[i - 1].trim();
        if let Some(m) = s.strip_prefix('#') {
            ki.push(m.strip_prefix(' ').unwrap_or(m).to_string());
        } else if s.starts_with('@') {
            // a jelölés (@bpf) az elemhez tartozik: átlépjük
        } else {
            break;
        }
        i -= 1;
    }
    ki.reverse();
    ki.join("\n")
}

fn modul_leirasa(sorok: &[&str]) -> String {
    let mut ki = Vec::new();
    for s in sorok {
        let t = s.trim();
        match t.strip_prefix('#') {
            Some(m) => ki.push(m.strip_prefix(' ').unwrap_or(m).to_string()),
            None => break,
        }
    }
    ki.join("\n")
}

/// Kódrészlet a leírásban: a megjegyzésben behúzott sorok (példák) kódblokkba kerülnek.
fn leiras_md(s: &str) -> String {
    let mut ki = String::new();
    let mut kodban = false;
    for sor in s.lines() {
        let kod = sor.starts_with("  ");
        if kod && !kodban {
            ki.push_str("```\n");
            kodban = true;
        } else if !kod && kodban {
            ki.push_str("```\n");
            kodban = false;
        }
        ki.push_str(if kod { sor.trim_start() } else { sor });
        ki.push('\n');
    }
    if kodban {
        ki.push_str("```\n");
    }
    ki
}

/// Egy modul leírása Markdownban.
pub fn modul(fajl: &Path) -> Result<String, String> {
    let src = std::fs::read_to_string(fajl).map_err(|e| format!("nem olvasható: {}: {}", fajl.display(), e))?;
    let tokenek = lexer::lex(&src).map_err(|e| e.render(&fajl.display().to_string(), &src))?;
    let m = parser::parse_src(tokenek, &src).map_err(|e| e.render(&fajl.display().to_string(), &src))?;
    let sorok: Vec<&str> = src.lines().collect();
    let nev = m
        .decl
        .as_ref()
        .map(|(n, _)| n.clone())
        .unwrap_or_else(|| fajl.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default());
    let mut ki = String::new();
    let _ = writeln!(ki, "## {}{}\n", if m.unsafe_ { "unsafe modul " } else { "modul " }, nev);
    let leiras = modul_leirasa(&sorok);
    if !leiras.is_empty() {
        ki.push_str(&leiras_md(&leiras));
        ki.push('\n');
    }
    let sor = |n: usize| sorok.get(n.saturating_sub(1)).map(|s| s.trim()).unwrap_or("");
    // egy definíció és behúzott mezősorai (rekord, felsorolt típus)
    let blokk = |n: usize| -> String {
        let mut b = vec![sor(n).to_string()];
        let alap = sorok.get(n - 1).map(|s| s.len() - s.trim_start().len()).unwrap_or(0);
        let mut i = n;
        while i < sorok.len() {
            let s = sorok[i];
            if s.trim().is_empty() || s.len() - s.trim_start().len() <= alap {
                break;
            }
            b.push(format!("    {}", s.trim()));
            i += 1;
        }
        b.join("\n")
    };
    let mut fuggvenyek = String::new();
    let mut tipusok = String::new();
    let mut konstansok = String::new();
    for item in &m.items {
        match item {
            Item::Function(f) if f.public => {
                let _ = writeln!(fuggvenyek, "```\n{}\n```", sor(f.pos.line));
                let d = megjegyzes_folotte(&sorok, f.pos.line);
                if !d.is_empty() {
                    fuggvenyek.push_str(&leiras_md(&d));
                }
                fuggvenyek.push('\n');
            }
            Item::Record(r) if r.public => {
                let _ = writeln!(tipusok, "```\n{}\n```", blokk(r.pos.line));
                let d = megjegyzes_folotte(&sorok, r.pos.line);
                if !d.is_empty() {
                    tipusok.push_str(&leiras_md(&d));
                }
                tipusok.push('\n');
            }
            Item::Enum(e) if e.public => {
                let _ = writeln!(tipusok, "```\n{}\n```", blokk(e.pos.line));
                let d = megjegyzes_folotte(&sorok, e.pos.line);
                if !d.is_empty() {
                    tipusok.push_str(&leiras_md(&d));
                }
                tipusok.push('\n');
            }
            Item::Const(c) if c.public => {
                let _ = writeln!(konstansok, "- `{}`", sor(c.pos.line));
                let d = megjegyzes_folotte(&sorok, c.pos.line);
                if !d.is_empty() {
                    let _ = writeln!(konstansok, "  – {}", d.replace('\n', " "));
                }
            }
            _ => {}
        }
    }
    if !tipusok.is_empty() {
        let _ = writeln!(ki, "### Típusok\n\n{}", tipusok);
    }
    if !konstansok.is_empty() {
        let _ = writeln!(ki, "### Konstansok\n\n{}", konstansok);
    }
    if !fuggvenyek.is_empty() {
        let _ = writeln!(ki, "### Függvények\n\n{}", fuggvenyek);
    }
    if tipusok.is_empty() && konstansok.is_empty() && fuggvenyek.is_empty() {
        ki.push_str("(nincs nyilvános eleme)\n\n");
    }
    Ok(ki)
}
