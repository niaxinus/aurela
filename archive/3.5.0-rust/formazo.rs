//! Formázó (`aurela fmt`): egységes behúzás (blokkonként 4 szóköz, a zárójeles folytatósorok a
//! zárójelmélység szerint), szóközök a műveleti jelek, vesszők, kettőspontok körül, felesleges
//! üres sorok és sorvégi szóközök nélkül. A szövegliterálokhoz és a megjegyzésekhez nem nyúl.
//!
//! Biztonság: az eredményt a lexer újra feldolgozza; ha a tokenek sorozata (a helyük nélkül) nem
//! azonos az eredetiével, a formázó hibát ad, és nem módosít – így a jelentés nem változhat.

use crate::lexer;
use crate::token::TokenKind;

const KULCSSZAVAK: &[&str] = &[
    "module", "use", "as", "pub", "const", "record", "enum", "match", "async", "await", "try", "fn", "return", "if",
    "elif", "else", "while", "for", "in", "break", "continue", "and", "or", "not", "test", "assert", "unsafe",
    "extern", "packed", "when",
];

const MUVELETEK: &[&str] = &[
    ":=", "==", "!=", "<=", ">=", "->", "=>", "+%", "-%", "*%", ">>", "2>", "2>>", "=", "<", ">", "+", "-", "*", "/",
    "%", "|>", "|",
];

/// Kifejezés végén állhat-e a token (utána jöhet a `2>` átirányítás).
fn operandus_vege(t: &Tok) -> bool {
    match t {
        Tok::Szoveg(_) => true,
        Tok::Szo(_) => !kulcsszo(t),
        Tok::Jel(s) => s == ")" || s == "]",
    }
}

/// Zárhat-e operandust a token a lexer atomszabálya szerint (`lexer::operandus_vege`): név (a
/// környezetfüggő `test`, `assert` is), literál, atom, `true` / `false`, záró zárójel.
fn atom_elott_operandus(t: &Tok) -> bool {
    match t {
        Tok::Szoveg(_) => true,
        Tok::Szo(s) => matches!(TokenKind::keyword(s), None | Some(TokenKind::True) | Some(TokenKind::False)),
        Tok::Jel(s) => s == ")" || s == "]" || s == "}",
    }
}

#[derive(Debug, Clone, PartialEq)]
enum Tok {
    /// azonosító, kulcsszó vagy szám
    Szo(String),
    /// szövegliterál (változatlanul, a `$` előtaggal együtt)
    Szoveg(String),
    /// műveleti jel vagy írásjel
    Jel(String),
}

/// Egy sor kódrésze és (ha van) a megjegyzés a vele együtt álló szóközökkel.
fn szetvalaszt(sor: &str) -> (Vec<Tok>, String) {
    let c: Vec<char> = sor.chars().collect();
    let mut ki = Vec::new();
    let mut i = 0;
    while i < c.len() {
        let ch = c[i];
        if ch == ' ' || ch == '\t' || ch == '\r' {
            i += 1;
            continue;
        }
        if ch == '#' {
            // a megjegyzés a kód utáni szóközökkel együtt változatlan marad
            let mut kezd = i;
            while kezd > 0 && c[kezd - 1] == ' ' {
                kezd -= 1;
            }
            let megj: String = c[kezd..].iter().collect();
            return (ki, megj);
        }
        if ch == '"' || (ch == '$' && c.get(i + 1) == Some(&'"')) {
            let kezd = i;
            if ch == '$' {
                i += 1;
            }
            i += 1;
            // a beágyazott kifejezésekben ({…}) idézőjel is állhat
            let mut melyseg = 0;
            while i < c.len() {
                match c[i] {
                    '\\' => i += 1,
                    '{' if ch == '$' && c.get(i + 1) != Some(&'{') => melyseg += 1,
                    '}' if ch == '$' && melyseg > 0 => melyseg -= 1,
                    '"' if melyseg > 0 => {
                        i += 1;
                        while i < c.len() && c[i] != '"' {
                            if c[i] == '\\' {
                                i += 1;
                            }
                            i += 1;
                        }
                    }
                    '"' => break,
                    _ => {}
                }
                i += 1;
            }
            i = (i + 1).min(c.len());
            ki.push(Tok::Szoveg(c[kezd..i].iter().collect()));
            continue;
        }
        // átirányítás: `2>` / `2>>` egybeírva, egy kifejezés után (a bash-hoz hasonlóan)
        if ch == '2' && c.get(i + 1) == Some(&'>') && ki.last().is_some_and(operandus_vege)
        {
            let n = if c.get(i + 2) == Some(&'>') { 3 } else { 2 };
            ki.push(Tok::Jel(c[i..i + n].iter().collect()));
            i += n;
            continue;
        }
        // atom (3.5): `:nev` egy szó, ha az előző token nem zárhat operandust (a lexer szabálya)
        if ch == ':'
            && c.get(i + 1).is_some_and(|x| x.is_alphabetic() || *x == '_')
            && (!ki.last().is_some_and(atom_elott_operandus)
                || (ki.len() == 1 && ki[0] == Tok::Szo("assert".into())))
        {
            let kezd = i;
            i += 1;
            while i < c.len() && (c[i].is_alphanumeric() || c[i] == '_') {
                i += 1;
            }
            ki.push(Tok::Szo(c[kezd..i].iter().collect()));
            continue;
        }
        if ch.is_alphanumeric() || ch == '_' {
            let kezd = i;
            let szam = ch.is_ascii_digit();
            while i < c.len() {
                let d = c[i];
                let folytat = d.is_alphanumeric()
                    || d == '_'
                    // tizedespont (de nem a `..` tartomány)
                    || (szam && d == '.' && c.get(i + 1).is_some_and(|x| x.is_ascii_digit()))
                    // kitevő előjele: 1e-5
                    || (szam && (d == '-' || d == '+') && matches!(c[i - 1], 'e' | 'E') && !c[kezd..i].iter().any(|x| matches!(x, 'x' | 'X')));
                if !folytat {
                    break;
                }
                i += 1;
            }
            ki.push(Tok::Szo(c[kezd..i].iter().collect()));
            continue;
        }
        // két karakteres jelek
        if i + 1 < c.len() {
            let ketto: String = c[i..i + 2].iter().collect();
            if MUVELETEK.contains(&ketto.as_str()) || ketto == ".." {
                ki.push(Tok::Jel(ketto));
                i += 2;
                continue;
            }
        }
        ki.push(Tok::Jel(ch.to_string()));
        i += 1;
    }
    (ki, String::new())
}

fn kulcsszo(t: &Tok) -> bool {
    matches!(t, Tok::Szo(s) if KULCSSZAVAK.contains(&s.as_str()))
}

fn muvelet(t: &Tok) -> bool {
    matches!(t, Tok::Jel(s) if MUVELETEK.contains(&s.as_str()))
}

fn nyito(t: &Tok) -> bool {
    matches!(t, Tok::Jel(s) if s == "(" || s == "[" || s == "{")
}

fn zaro(t: &Tok) -> bool {
    matches!(t, Tok::Jel(s) if s == ")" || s == "]" || s == "}")
}

fn jel(t: &Tok, s: &str) -> bool {
    matches!(t, Tok::Jel(x) if x == s)
}

/// Előjelként (egyoperandusú) áll-e a `-` az előző token után.
fn elojel(elozo: Option<&Tok>) -> bool {
    match elozo {
        None => true,
        Some(t) => muvelet(t) || nyito(t) || jel(t, ",") || jel(t, ":") || kulcsszo(t),
    }
}

/// A `(`-tól (a `tokok[0]`) a párjáig, és utána `=>` áll-e: async lambda (nem `async(…)` indítás).
/// Ha a pár nem ezen a soron záródik, lambdának veszi (a régi, szóközös alak marad).
fn async_lambda_jon(tokok: &[Tok]) -> bool {
    let mut melyseg = 0;
    for (i, t) in tokok.iter().enumerate() {
        if nyito(t) {
            melyseg += 1;
        } else if zaro(t) {
            melyseg -= 1;
            if melyseg == 0 {
                return tokok.get(i + 1).is_some_and(|n| jel(n, "=>"));
            }
        }
    }
    true
}

/// A tokenek összefűzése a szóközszabályokkal.
fn osszefuz(tokok: &[Tok]) -> String {
    let mut ki = String::new();
    for (i, t) in tokok.iter().enumerate() {
        let elozo = if i > 0 { Some(&tokok[i - 1]) } else { None };
        let elo_elozo = if i > 1 { Some(&tokok[i - 2]) } else { None };
        let szokoz = match elozo {
            None => false,
            Some(p) => {
                // az előző token egyoperandusú `-`, `@`, `.`, `..` vagy nyitó zárójel: nincs szóköz
                let p_elojel = jel(p, "-") && elojel(elo_elozo);
                if p_elojel || jel(p, "@") || jel(p, ".") || jel(p, "..") || nyito(p) || jel(p, "!") {
                    false
                } else if zaro(t) || jel(t, ",") || jel(t, ":") || jel(t, ".") || jel(t, "..") {
                    false
                } else if jel(t, "!") {
                    // típusban: int!, -> !
                    muvelet(p)
                } else if jel(t, "-") && elojel(Some(p)) {
                    // egyoperandusú mínusz: a szóköz az előző tokentől függ
                    !nyito(p)
                } else if muvelet(t) || muvelet(p) {
                    true
                } else if jel(t, "(") && matches!(p, Tok::Szo(s) if s == "async") {
                    // `async(f, …)` (3.5, indítás) szóköz nélkül, mint egy hívás; az
                    // `async (x: int) =>` lambda szóközzel
                    async_lambda_jon(&tokok[i..])
                } else if jel(t, "(") || jel(t, "[") {
                    // hívás, index, generikus: név után szóköz nélkül; kulcsszó után és a
                    // `use modul (nevek)` sorban szóközzel
                    kulcsszo(p) || jel(p, ",") || jel(p, ":") || (jel(t, "(") && matches!(tokok.first(), Some(Tok::Szo(u)) if u == "use"))
                } else if jel(t, "{") {
                    !(matches!(p, Tok::Szo(_)) && !kulcsszo(p)) || jel(p, ",")
                } else {
                    true
                }
            }
        };
        if szokoz {
            ki.push(' ');
        }
        match t {
            Tok::Szo(s) | Tok::Szoveg(s) | Tok::Jel(s) => ki.push_str(s),
        }
    }
    ki
}

/// A formázott forrás; hiba, ha a forrás nem értelmezhető, vagy a formázás a tokeneket
/// megváltoztatná (ez a formázó hibája volna).
pub fn formaz(src: &str) -> Result<String, String> {
    let eredeti = lexer::lex(src).map_err(|e| e.to_string())?;
    let mut ki = String::new();
    let mut blokkok: Vec<usize> = vec![0]; // az eredeti behúzások
    let mut melyseg: i64 = 0; // zárójelmélység a sorok között
    let mut utasitas_szint = 0usize; // a folytatósorok alapja
    let mut ures_sorok = 0;
    for sor in src.lines() {
        let tartalom = sor.trim_end();
        if tartalom.trim().is_empty() {
            ures_sorok += 1;
            continue;
        }
        let (tokok, megj) = szetvalaszt(tartalom);
        let behuzas = tartalom.len() - tartalom.trim_start().len();
        let szint;
        if melyseg > 0 {
            // folytatósor: a megnyitó utasítás szintje + a nyitva maradt zárójelek (a sor elején
            // álló zárójelek már a csökkentett mélységen)
            let mut d = melyseg;
            for t in &tokok {
                if zaro(t) {
                    d -= 1;
                } else {
                    break;
                }
            }
            szint = utasitas_szint * 4 + 4 * d.max(0) as usize;
        } else if tokok.is_empty() {
            // csak megjegyzés: a legközelebbi nem nagyobb blokkszinthez igazítva
            let k = blokkok.iter().rposition(|&b| b <= behuzas).unwrap_or(0);
            let k = if behuzas > *blokkok.last().unwrap() { blokkok.len() } else { k };
            szint = k * 4;
        } else {
            if behuzas > *blokkok.last().unwrap() {
                blokkok.push(behuzas);
            } else {
                while blokkok.len() > 1 && behuzas < *blokkok.last().unwrap() {
                    blokkok.pop();
                }
            }
            utasitas_szint = blokkok.len() - 1;
            szint = utasitas_szint * 4;
        }
        if ures_sorok > 0 && !ki.is_empty() {
            ki.push('\n');
        }
        ures_sorok = 0;
        ki.push_str(&" ".repeat(szint));
        let kod = osszefuz(&tokok);
        ki.push_str(&kod);
        if !megj.is_empty() {
            if kod.is_empty() {
                ki.push_str(megj.trim_start());
            } else {
                ki.push_str(&megj);
            }
        }
        ki.push('\n');
        for t in &tokok {
            if nyito(t) {
                melyseg += 1;
            } else if zaro(t) {
                melyseg -= 1;
            }
        }
    }
    // ellenőrzés: azonos tokenek
    let uj = lexer::lex(&ki).map_err(|e| format!("a formázás érvénytelen forrást adott ({}) – ez a formázó hibája", e))?;
    let fajtak = |v: &[crate::token::Token]| v.iter().map(|t| t.kind.clone()).collect::<Vec<TokenKind>>();
    if fajtak(&eredeti) != fajtak(&uj) || egybeirt_jelek(&eredeti) != egybeirt_jelek(&uj) {
        return Err("a formázás megváltoztatná a tokeneket – ez a formázó hibája, a fájl változatlan marad".into());
    }
    Ok(ki)
}

/// Azok a tokenhelyek, ahol egy `>` (vagy a `2`) és az utána álló `>` egybe van írva: ettől
/// függ, hogy `>>` / `2>` átirányítás-e, ezért a formázás sem változtathat rajta.
fn egybeirt_jelek(v: &[crate::token::Token]) -> Vec<usize> {
    // a `2` csak kifejezés után lehet átirányítás (`x := 2>1` összehasonlítás, az szabadon formázható)
    let operandus_utan = |i: usize| {
        i > 0
            && matches!(v[i - 1].kind, TokenKind::Ident(_) | TokenKind::Str(_) | TokenKind::RParen | TokenKind::RBracket)
            && v[i - 1].pos.line == v[i].pos.line
    };
    v.windows(2)
        .enumerate()
        .filter(|(i, w)| {
            (w[0].kind == TokenKind::Gt || (w[0].kind == TokenKind::Int(2) && operandus_utan(*i)))
                && w[1].kind == TokenKind::Gt
                && w[0].pos.line == w[1].pos.line
                && w[0].pos.col + 1 == w[1].pos.col
        })
        .map(|(i, _)| i)
        .collect()
}

#[cfg(test)]
mod tests {
    use super::formaz;

    #[test]
    fn szokozok_es_behuzas() {
        let be = "fn f(a:int,b :int)->int\n  x:=a+-b*( 2 )\n  if x>=0 and not(x==1)\n      return x\n  xs := [1,2 , 3][0]\n  return -x\n";
        let ki = formaz(be).unwrap();
        assert_eq!(ki, "fn f(a: int, b: int) -> int\n    x := a + -b * (2)\n    if x >= 0 and not (x == 1)\n        return x\n    xs := [1, 2, 3][0]\n    return -x\n");
        assert_eq!(formaz(&ki).unwrap(), ki);
    }

    #[test]
    fn szoveg_megjegyzes_folytatosor() {
        let be = "fn f()\n    s := $\"a{ x+1 }\"   # megjegyzés  ,itt\n    m := g(1,\n            2)\n\n\n\n    t := s+\"#nem megjegyzés\"\n";
        let ki = formaz(be).unwrap();
        assert_eq!(ki, "fn f()\n    s := $\"a{ x+1 }\"   # megjegyzés  ,itt\n    m := g(1,\n        2)\n\n    t := s + \"#nem megjegyzés\"\n");
    }

    #[test]
    fn atiranyitas_egyben_marad() {
        let be = "fn main()\n    f(1)>>\"a\"\n    g()  2>\"b\"\n    h()2>>\"c\" <\"d\"\n    x := 2>1\n";
        let ki = formaz(be).unwrap();
        assert_eq!(ki, "fn main()\n    f(1) >> \"a\"\n    g() 2> \"b\"\n    h() 2>> \"c\" < \"d\"\n    x := 2 > 1\n");
        assert_eq!(formaz(&ki).unwrap(), ki);
    }

    #[test]
    fn tipusok_es_generikusok() {
        let be = "fn f[T](xs:[T],m:{string:int})->T!\n    return xs[0]\nfn g() -> !\n    return\n";
        assert_eq!(formaz(be).unwrap(), "fn f[T](xs: [T], m: {string: int}) -> T!\n    return xs[0]\nfn g() -> !\n    return\n");
        assert_eq!(formaz("use io (print,sor)\nuse a.b\n").unwrap(), "use io (print, sor)\nuse a.b\n");
    }

    #[test]
    fn atom_es_pipe() {
        let be = "fn main()\n    a:=:ok\n    m := {:x:1,:y :2}\n    r := (:ok,5)\n    v := xs|>szur(f)|>rendez()\n    p := Pont(x:1)\n    match r\n        (:ok,n) when n>0 => print(n)\n        _ => print(:hiba)\n";
        let ki = formaz(be).unwrap();
        assert_eq!(
            ki,
            "fn main()\n    a := :ok\n    m := {:x: 1, :y: 2}\n    r := (:ok, 5)\n    v := xs |> szur(f) |> rendez()\n    p := Pont(x: 1)\n    match r\n        (:ok, n) when n > 0 => print(n)\n        _ => print(:hiba)\n"
        );
        assert_eq!(formaz(&ki).unwrap(), ki);
    }

    #[test]
    fn async_inditas_es_lambda() {
        let be = "fn main()\n    t := async (:halasztott, f, \"x\")\n    l := async(x: int) => x\n    m := async (x, y) =>\n        return x\n";
        let ki = formaz(be).unwrap();
        assert_eq!(ki, "fn main()\n    t := async(:halasztott, f, \"x\")\n    l := async (x: int) => x\n    m := async (x, y) =>\n        return x\n");
        assert_eq!(formaz(&ki).unwrap(), ki);
    }
}
