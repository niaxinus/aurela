//! A `bit` modul műveletei LLVM IR-ként. A CPU- és a GPU-kódgenerátor is ezt használja,
//! így a két úton a jelentés garantáltan azonos.
//!
//! Minden művelet 64 bites egészen dolgozik, és minden bemenetre jól definiált:
//! a tartományon kívüli eltolás / bitindex nem okoz meghatározatlan viselkedést.

use std::fmt::Write as _;

use crate::tast::BitOp;

/// A `@llvm.ctpop.i64` deklarációja (a `szamol` használja).
pub const CTPOP_DECL: &str = "declare i64 @llvm.ctpop.i64(i64)";

/// Kibocsátja a műveletet; `fresh` új regiszternevet ad, a sorok az `out`-ba kerülnek.
/// Az eredmény regisztere (vagy literálja) a visszatérési érték; a `van` eredménye i1, a többié i64.
pub fn emit(op: BitOp, a: &[String], fresh: &mut dyn FnMut() -> String, out: &mut String) -> String {
    let mut v = |out: &mut String, instr: String| -> String {
        let t = fresh();
        let _ = writeln!(out, "  {} = {}", t, instr);
        t
    };
    match op {
        BitOp::Es => v(out, format!("and i64 {}, {}", a[0], a[1])),
        BitOp::Vagy => v(out, format!("or i64 {}, {}", a[0], a[1])),
        BitOp::Kizaro => v(out, format!("xor i64 {}, {}", a[0], a[1])),
        BitOp::Nem => v(out, format!("xor i64 {}, -1", a[0])),
        BitOp::Szamol => v(out, format!("call i64 @llvm.ctpop.i64(i64 {})", a[0])),
        // eltolás: 0..63 közötti lépésszámon kívül minden bit kicsúszik
        BitOp::Balra | BitOp::Jobbra | BitOp::JobbraElojeles => {
            let ok = v(out, format!("icmp ult i64 {}, 64", a[1]));
            let n = v(out, format!("and i64 {}, 63", a[1]));
            let instr = match op {
                BitOp::Balra => "shl",
                BitOp::Jobbra => "lshr",
                _ => "ashr",
            };
            let s = v(out, format!("{} i64 {}, {}", instr, a[0], n));
            let fill = if op == BitOp::JobbraElojeles {
                // előjeles eltolásnál a túl nagy lépés az előjelbittel tölt fel
                let neg = v(out, format!("icmp slt i64 {}, 0", a[0]));
                v(out, format!("select i1 {}, i64 -1, i64 0", neg))
            } else {
                "0".to_string()
            };
            v(out, format!("select i1 {}, i64 {}, i64 {}", ok, s, fill))
        }
        // egyes bitek: a 0..63-on kívüli index nem létező bit (van: false, módosítás: nincs)
        BitOp::Van => {
            let ok = v(out, format!("icmp ult i64 {}, 64", a[1]));
            let n = v(out, format!("and i64 {}, 63", a[1]));
            let s = v(out, format!("lshr i64 {}, {}", a[0], n));
            let b = v(out, format!("and i64 {}, 1", s));
            let nz = v(out, format!("icmp ne i64 {}, 0", b));
            v(out, format!("select i1 {}, i1 {}, i1 false", ok, nz))
        }
        BitOp::Beallit | BitOp::Torol | BitOp::Valt => {
            let ok = v(out, format!("icmp ult i64 {}, 64", a[1]));
            let n = v(out, format!("and i64 {}, 63", a[1]));
            let one = v(out, format!("shl i64 1, {}", n));
            let r = match op {
                BitOp::Beallit => v(out, format!("or i64 {}, {}", a[0], one)),
                BitOp::Valt => v(out, format!("xor i64 {}, {}", a[0], one)),
                _ => {
                    let inv = v(out, format!("xor i64 {}, -1", one));
                    v(out, format!("and i64 {}, {}", a[0], inv))
                }
            };
            v(out, format!("select i1 {}, i64 {}, i64 {}", ok, r, a[0]))
        }
        // maszk(n): az alsó n bit egyes (n <= 0: 0, n >= 64: minden bit)
        BitOp::Maszk => {
            let ge = v(out, format!("icmp sge i64 {}, 64", a[0]));
            let le = v(out, format!("icmp sle i64 {}, 0", a[0]));
            let n = v(out, format!("and i64 {}, 63", a[0]));
            let s = v(out, format!("shl i64 1, {}", n));
            let m = v(out, format!("sub i64 {}, 1", s));
            let r = v(out, format!("select i1 {}, i64 0, i64 {}", le, m));
            v(out, format!("select i1 {}, i64 -1, i64 {}", ge, r))
        }
        // forgatás az alsó w biten (w a 1..64 tartományba igazítva); az eredmény is w bites
        BitOp::ForgatBalra | BitOp::ForgatJobbra => {
            let (x, n, w) = (&a[0], &a[1], &a[2]);
            let lo = v(out, format!("icmp slt i64 {}, 1", w));
            let w1 = v(out, format!("select i1 {}, i64 1, i64 {}", lo, w));
            let hi = v(out, format!("icmp sgt i64 {}, 64", w1));
            let wc = v(out, format!("select i1 {}, i64 64, i64 {}", hi, w1));
            let is64 = v(out, format!("icmp eq i64 {}, 64", wc));
            let wm = v(out, format!("and i64 {}, 63", wc));
            let sh = v(out, format!("shl i64 1, {}", wm));
            let sm = v(out, format!("sub i64 {}, 1", sh));
            let mask = v(out, format!("select i1 {}, i64 -1, i64 {}", is64, sm));
            let val = v(out, format!("and i64 {}, {}", x, mask));
            // k = n mod w, a [0, w) tartományban (negatív n is helyes)
            let k = v(out, format!("srem i64 {}, {}", n, wc));
            let kneg = v(out, format!("icmp slt i64 {}, 0", k));
            let kp = v(out, format!("add i64 {}, {}", k, wc));
            let k2 = v(out, format!("select i1 {}, i64 {}, i64 {}", kneg, kp, k));
            // jobbra forgatás k-val = balra forgatás (w - k) mod w-vel
            let left = if op == BitOp::ForgatBalra {
                k2
            } else {
                let t = v(out, format!("sub i64 {}, {}", wc, k2));
                let full = v(out, format!("icmp eq i64 {}, {}", t, wc));
                v(out, format!("select i1 {}, i64 0, i64 {}", full, t))
            };
            let l = v(out, format!("shl i64 {}, {}", val, left));
            let ramt = v(out, format!("sub i64 {}, {}", wc, left));
            let rok = v(out, format!("icmp ult i64 {}, 64", ramt));
            let ra = v(out, format!("and i64 {}, 63", ramt));
            let rr = v(out, format!("lshr i64 {}, {}", val, ra));
            let r = v(out, format!("select i1 {}, i64 {}, i64 0", rok, rr));
            let res = v(out, format!("or i64 {}, {}", l, r));
            v(out, format!("and i64 {}, {}", res, mask))
        }
    }
}

/// A `bit` modul függvényei: (művelet, paraméterek száma). A `van` bool-t ad, a többi int-et.
pub fn lookup(name: &str) -> Option<(BitOp, usize)> {
    Some(match name {
        "es" => (BitOp::Es, 2),
        "vagy" => (BitOp::Vagy, 2),
        "kizaro" => (BitOp::Kizaro, 2),
        "nem" => (BitOp::Nem, 1),
        "balra" => (BitOp::Balra, 2),
        "jobbra" => (BitOp::Jobbra, 2),
        "jobbra_elojeles" => (BitOp::JobbraElojeles, 2),
        "forgat_balra" => (BitOp::ForgatBalra, 3),
        "forgat_jobbra" => (BitOp::ForgatJobbra, 3),
        "szamol" => (BitOp::Szamol, 1),
        "van" => (BitOp::Van, 2),
        "beallit" => (BitOp::Beallit, 2),
        "torol" => (BitOp::Torol, 2),
        "valt" => (BitOp::Valt, 2),
        "maszk" => (BitOp::Maszk, 1),
        _ => return None,
    })
}
