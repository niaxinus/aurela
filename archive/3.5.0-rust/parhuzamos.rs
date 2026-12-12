//! A párhuzamos listaműveletek (`par_map`, `par_filter`, `par_reduce`, 3.6) ellenőrzése: a több
//! szálon futó függvényt (és mindent, amit hív) a képesség-ellenőrző a `Cel::Parhuzamos`
//! tiltólistájával vizsgálja. A memóriabiztonságot a futtatókörnyezet adja (atomikus ARC,
//! copy-on-write, érték szerint elkapott változók); ez az ellenőrzés a determinizmust és a
//! holtpontmentességet védi: a törzs nem érhet modulváltozót (az állapotzárat a hívó tarthatja),
//! nem írhat ki, nem végezhet I/O-t és nem várakozhat.

use std::collections::HashMap;

use crate::error::CompileError;
use crate::gpu::{kernel_symbol, visit_stmt};
use crate::kepesseg::{self, Cel, FnKep};
use crate::tast::*;

pub fn validate(p: &TProgram, tabla: &HashMap<String, FnKep>) -> Result<(), (usize, CompileError)> {
    let mut sites = Vec::new();
    for f in &p.functions {
        for s in &f.body {
            visit_stmt(s, &mut |e| {
                if let TExprKind::ListOp { op, func, site, .. } = &e.kind {
                    if op.parhuzamos() {
                        sites.push((kernel_symbol(func).to_string(), *site));
                    }
                }
            });
        }
    }
    for (symbol, (module, pos)) in sites {
        kepesseg::ellenoriz(tabla, &symbol, Cel::Parhuzamos).map_err(|s| {
            let hol = if s.pos.line != pos.line || s.modul != module { format!(" ({}. sor)", s.pos.line) } else { String::new() };
            (
                module,
                CompileError::new(pos, format!("ez a függvény nem futtatható párhuzamosan: {}{}{}", s.ok, hol, s.lanc_szoveg())),
            )
        })?;
    }
    Ok(())
}
