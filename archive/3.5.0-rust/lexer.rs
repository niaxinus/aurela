//! Lexer: forrásszöveg → tokenek.
//!
//! A blokkokat a behúzás jelöli (Python-algoritmus): egy veremben tartjuk a
//! nyitott behúzási szinteket; mélyebb sor `Indent`-et, sekélyebb sor egy vagy
//! több `Dedent`-et generál. Zárójelen belül a sortörés és a behúzás nem számít.

use crate::error::{CompileError, Pos, Result};
use crate::token::{Token, TokenKind};

pub fn lex(src: &str) -> Result<Vec<Token>> {
    let mut tokens: Vec<Token> = Vec::new();
    let mut indents: Vec<usize> = vec![0];
    let mut depth: usize = 0; // zárójel-mélység
    let mut open_brackets: Vec<char> = Vec::new();
    let mut last_paren = Pos::new(1, 1);
    let mut line_count = 0;

    for (idx, line) in src.lines().enumerate() {
        let line_no = idx + 1;
        line_count = line_no;
        let chars: Vec<char> = line.chars().collect();
        let mut col = 0usize;

        if depth == 0 {
            while col < chars.len() && (chars[col] == ' ' || chars[col] == '\t') {
                if chars[col] == '\t' {
                    return Err(CompileError::new(
                        Pos::new(line_no, col + 1),
                        "tabulátor nem használható behúzásra, használj szóközt",
                    ));
                }
                col += 1;
            }
            // Üres vagy csak megjegyzést tartalmazó sor: nem számít a behúzásba.
            if col == chars.len() || chars[col] == '#' || chars[col] == '\r' {
                continue;
            }
            let current = *indents.last().unwrap();
            if col > current {
                indents.push(col);
                tokens.push(Token::new(TokenKind::Indent, Pos::new(line_no, 1)));
            } else if col < current {
                while col < *indents.last().unwrap() {
                    indents.pop();
                    tokens.push(Token::new(TokenKind::Dedent, Pos::new(line_no, col + 1)));
                }
                if col != *indents.last().unwrap() {
                    return Err(CompileError::new(
                        Pos::new(line_no, col + 1),
                        "a behúzás nem illeszkedik egyik külső blokk szintjéhez sem",
                    ));
                }
            }
        }

        while col < chars.len() {
            let c = chars[col];
            let pos = Pos::new(line_no, col + 1);
            let next = chars.get(col + 1).copied();
            macro_rules! simple {
                ($kind:expr, $len:expr) => {{
                    tokens.push(Token::new($kind, pos));
                    col += $len;
                }};
            }
            match c {
                ' ' | '\t' | '\r' => col += 1,
                '#' => break,
                '0' if matches!(next, Some('x' | 'X' | 'b' | 'B' | 'o' | 'O')) => {
                    // 0xFF, 0b1010, 0o17 (aláhúzás tagolásra megengedett)
                    let radix = match next {
                        Some('x' | 'X') => 16,
                        Some('b' | 'B') => 2,
                        _ => 8,
                    };
                    col += 2;
                    let mut digits = String::new();
                    while col < chars.len() && (chars[col].is_ascii_alphanumeric() || chars[col] == '_') {
                        if chars[col] != '_' {
                            digits.push(chars[col]);
                        }
                        col += 1;
                    }
                    // 64 bites mintaként értelmezzük: 0xFFFFFFFFFFFFFFFF == -1
                    let value = u64::from_str_radix(&digits, radix).map_err(|_| {
                        CompileError::new(pos, format!("hibás {}-es számrendszerű szám", radix))
                    })?;
                    tokens.push(Token::new(TokenKind::Int(value as i64), pos));
                }
                '0'..='9' => {
                    let start = col;
                    let mut text = String::new();
                    let mut is_float = false;
                    let take_digits = |col: &mut usize, text: &mut String| {
                        while *col < chars.len() && (chars[*col].is_ascii_digit() || chars[*col] == '_') {
                            if chars[*col] != '_' {
                                text.push(chars[*col]);
                            }
                            *col += 1;
                        }
                    };
                    take_digits(&mut col, &mut text);
                    // tizedes rész: csak ha a pont után számjegy jön
                    if col + 1 < chars.len() && chars[col] == '.' && chars[col + 1].is_ascii_digit() {
                        is_float = true;
                        text.push('.');
                        col += 1;
                        take_digits(&mut col, &mut text);
                    }
                    // kitevő: 1e9, 2.5e-3
                    if col < chars.len() && (chars[col] == 'e' || chars[col] == 'E') {
                        let mut look = col + 1;
                        if look < chars.len() && (chars[look] == '+' || chars[look] == '-') {
                            look += 1;
                        }
                        if look < chars.len() && chars[look].is_ascii_digit() {
                            is_float = true;
                            text.push('e');
                            text.extend(&chars[col + 1..look]);
                            col = look;
                            take_digits(&mut col, &mut text);
                        }
                    }
                    if col < chars.len() && is_ident_char(chars[col]) {
                        return Err(CompileError::new(
                            Pos::new(line_no, start + 1),
                            "hibás számliterál",
                        ));
                    }
                    let kind = if is_float {
                        TokenKind::Float(text.parse().map_err(|_| {
                            CompileError::new(pos, "hibás lebegőpontos szám")
                        })?)
                    } else {
                        TokenKind::Int(text.parse().map_err(|_| {
                            CompileError::new(pos, "a szám túl nagy (legfeljebb 64 bites egész)")
                        })?)
                    };
                    tokens.push(Token::new(kind, pos));
                }
                c if is_ident_start(c) => {
                    let start = col;
                    while col < chars.len() && is_ident_char(chars[col]) {
                        col += 1;
                    }
                    let word: String = chars[start..col].iter().collect();
                    let kind = TokenKind::keyword(&word).unwrap_or(TokenKind::Ident(word));
                    tokens.push(Token::new(kind, pos));
                }
                '$' if next == Some('"') => {
                    // szövegbe ágyazott kifejezés: $"…{kif}…", a {{ és a }} kapcsos zárójelet ír
                    let mut darabok: Vec<(bool, String, Pos)> = Vec::new();
                    let mut szoveg = String::new();
                    col += 2;
                    loop {
                        match chars.get(col) {
                            None => return Err(CompileError::new(pos, "lezáratlan szövegliterál")),
                            Some('"') => {
                                col += 1;
                                break;
                            }
                            Some('{') if chars.get(col + 1) == Some(&'{') => {
                                szoveg.push('{');
                                col += 2;
                            }
                            Some('}') if chars.get(col + 1) == Some(&'}') => {
                                szoveg.push('}');
                                col += 2;
                            }
                            Some('}') => {
                                return Err(CompileError::new(Pos::new(line_no, col + 1), "magányos '}' a szövegben (kapcsos zárójel: }})"))
                            }
                            Some('{') => {
                                if !szoveg.is_empty() {
                                    darabok.push((false, std::mem::take(&mut szoveg), pos));
                                }
                                let kezd = col + 1;
                                let mut melyseg = 1;
                                let mut j = kezd;
                                let mut idezet = false;
                                while j < chars.len() {
                                    let c = chars[j];
                                    if idezet {
                                        if c == '\\' {
                                            j += 1;
                                        } else if c == '"' {
                                            idezet = false;
                                        }
                                    } else if c == '"' {
                                        idezet = true;
                                    } else if c == '{' {
                                        melyseg += 1;
                                    } else if c == '}' {
                                        melyseg -= 1;
                                        if melyseg == 0 {
                                            break;
                                        }
                                    }
                                    j += 1;
                                }
                                if j >= chars.len() {
                                    return Err(CompileError::new(Pos::new(line_no, col + 1), "lezáratlan { a szövegben"));
                                }
                                let kif: String = chars[kezd..j].iter().collect();
                                if kif.trim().is_empty() {
                                    return Err(CompileError::new(Pos::new(line_no, col + 1), "üres {} a szövegben"));
                                }
                                darabok.push((true, kif, Pos::new(line_no, kezd + 1)));
                                col = j + 1;
                            }
                            Some('\\') => {
                                let esc = chars.get(col + 1).copied();
                                let c = match esc {
                                    Some('n') => '\n',
                                    Some('t') => '\t',
                                    Some('r') => '\r',
                                    Some('e') => '\x1b',
                                    Some('\\') => '\\',
                                    Some('"') => '"',
                                    Some('0') => '\0',
                                    _ => return Err(CompileError::new(Pos::new(line_no, col + 1), "ismeretlen escape-szekvencia a beágyazott szövegben (lehet: \\n \\t \\r \\e \\0 \\\\ \\\")")),
                                };
                                szoveg.push(c);
                                col += 2;
                            }
                            Some(c) => {
                                szoveg.push(*c);
                                col += 1;
                            }
                        }
                    }
                    if !szoveg.is_empty() || darabok.is_empty() {
                        darabok.push((false, szoveg, pos));
                    }
                    tokens.push(Token::new(TokenKind::Beagyazott(darabok), pos));
                }
                '"' => {
                    col += 1;
                    let mut value = String::new();
                    loop {
                        match chars.get(col) {
                            None => {
                                return Err(CompileError::new(pos, "lezáratlan szövegliterál"))
                            }
                            Some('"') => {
                                col += 1;
                                break;
                            }
                            Some('\\') => {
                                let esc = chars.get(col + 1).copied();
                                let esc_pos = Pos::new(line_no, col + 1);
                                let hex = |from: usize, to: usize| -> Option<u32> {
                                    let digits: String = chars.get(from..to)?.iter().collect();
                                    if digits.is_empty() || !digits.chars().all(|c| c.is_ascii_hexdigit()) {
                                        return None;
                                    }
                                    u32::from_str_radix(&digits, 16).ok()
                                };
                                match esc {
                                    // \xHH: egy ASCII karakter (00–7F) kódja, pl. "\x1b" az ESC
                                    Some('x') => {
                                        let code = hex(col + 2, col + 4).filter(|c| *c <= 0x7F).ok_or_else(|| {
                                            CompileError::new(esc_pos, "a \\x után két hexadecimális jegy jön, legfeljebb 7F (ASCII); más karakterhez: \\u{...}")
                                        })?;
                                        value.push(char::from_u32(code).unwrap());
                                        col += 4;
                                        continue;
                                    }
                                    // \u{HHHH}: tetszőleges Unicode-karakter
                                    Some('u') => {
                                        let close = (col + 3..chars.len().min(col + 11)).find(|i| chars[*i] == '}');
                                        let ch = match (chars.get(col + 2), close) {
                                            (Some('{'), Some(end)) => hex(col + 3, end).and_then(char::from_u32).map(|c| (c, end)),
                                            _ => None,
                                        };
                                        let Some((c, end)) = ch else {
                                            return Err(CompileError::new(esc_pos, "a \\u után kapcsos zárójelben egy Unicode-kód jön, pl. \\u{e9}"));
                                        };
                                        value.push(c);
                                        col = end + 1;
                                        continue;
                                    }
                                    _ => {}
                                }
                                value.push(match esc {
                                    Some('n') => '\n',
                                    Some('t') => '\t',
                                    Some('r') => '\r',
                                    Some('e') => '\x1b',
                                    Some('\\') => '\\',
                                    Some('"') => '"',
                                    Some('0') => '\0',
                                    _ => {
                                        return Err(CompileError::new(
                                            esc_pos,
                                            "ismeretlen escape-szekvencia (lehet: \\n \\t \\r \\e \\0 \\\\ \\\" \\xHH \\u{...})",
                                        ))
                                    }
                                });
                                col += 2;
                            }
                            Some(&ch) => {
                                value.push(ch);
                                col += 1;
                            }
                        }
                    }
                    tokens.push(Token::new(TokenKind::Str(value), pos));
                }
                '(' | '[' | '{' => {
                    depth += 1;
                    last_paren = pos;
                    open_brackets.push(c);
                    let kind = match c {
                        '(' => TokenKind::LParen,
                        '[' => TokenKind::LBracket,
                        _ => TokenKind::LBrace,
                    };
                    simple!(kind, 1);
                }
                ')' | ']' | '}' => {
                    let (want, kind) = match c {
                        ')' => ('(', TokenKind::RParen),
                        ']' => ('[', TokenKind::RBracket),
                        _ => ('{', TokenKind::RBrace),
                    };
                    if open_brackets.pop() != Some(want) {
                        return Err(CompileError::new(pos, format!("nyitópár nélküli '{}'", c)));
                    }
                    depth -= 1;
                    simple!(kind, 1);
                }
                '+' if next == Some('%') => simple!(TokenKind::PlusWrap, 2),
                '+' => simple!(TokenKind::Plus, 1),
                '*' if next == Some('%') => simple!(TokenKind::StarWrap, 2),
                '*' => simple!(TokenKind::Star, 1),
                '/' => simple!(TokenKind::Slash, 1),
                '%' => simple!(TokenKind::Percent, 1),
                ',' => simple!(TokenKind::Comma, 1),
                '|' if next == Some('>') => simple!(TokenKind::Pipe, 2),
                '|' => simple!(TokenKind::Bar, 1),
                '@' => simple!(TokenKind::At, 1),
                ':' if next == Some('=') => simple!(TokenKind::ColonAssign, 2),
                ':' if next.map_or(false, is_ident_start) && atom_johet(&tokens) => {
                    // atom (3.5): `:nev`, ha az előző token nem zárhat operandust (különben
                    // típusjelölés, szótárelem vagy névvel adott argumentum kettőspontja)
                    let start = col + 1;
                    col = start;
                    while col < chars.len() && is_ident_char(chars[col]) {
                        col += 1;
                    }
                    let nev: String = chars[start..col].iter().collect();
                    tokens.push(Token::new(TokenKind::Atom(nev), pos));
                }
                ':' => simple!(TokenKind::Colon, 1),
                '.' if next == Some('.') => simple!(TokenKind::DotDot, 2),
                '.' => simple!(TokenKind::Dot, 1),
                '-' if next == Some('>') => simple!(TokenKind::Arrow, 2),
                '-' if next == Some('%') => simple!(TokenKind::MinusWrap, 2),
                '-' => simple!(TokenKind::Minus, 1),
                '=' if next == Some('=') => simple!(TokenKind::EqEq, 2),
                '=' if next == Some('>') => simple!(TokenKind::FatArrow, 2),
                '=' => simple!(TokenKind::Assign, 1),
                '!' if next == Some('=') => simple!(TokenKind::NotEq, 2),
                '!' => simple!(TokenKind::Bang, 1),
                '<' if next == Some('=') => simple!(TokenKind::Le, 2),
                '<' => simple!(TokenKind::Lt, 1),
                '>' if next == Some('=') => simple!(TokenKind::Ge, 2),
                '>' => simple!(TokenKind::Gt, 1),
                other => {
                    return Err(CompileError::new(
                        pos,
                        format!("ismeretlen karakter: '{}'", other),
                    ))
                }
            }
        }

        if depth == 0 {
            tokens.push(Token::new(TokenKind::Newline, Pos::new(line_no, chars.len() + 1)));
        }
    }

    if depth > 0 {
        return Err(CompileError::new(last_paren, "lezáratlan zárójel"));
    }
    let end = Pos::new(line_count + 1, 1);
    while indents.len() > 1 {
        indents.pop();
        tokens.push(Token::new(TokenKind::Dedent, end));
    }
    tokens.push(Token::new(TokenKind::Eof, end));
    Ok(tokens)
}

/// Állhat-e atom a következő helyen: csak ha az előző token nem zárhat operandust
/// (`x: int`, `{k: v}`, `f(x: 1)`, `[T: Szam]` kettőspontja így változatlan marad).
pub fn atom_johet(tokens: &[Token]) -> bool {
    match tokens.last().map(|t| &t.kind) {
        None => true,
        // a sor eleji `assert` (környezetfüggő szó, a lexernek név) után kifejezés jön
        Some(TokenKind::Ident(n)) if n == "assert" => matches!(
            tokens.len().checked_sub(2).map(|i| &tokens[i].kind),
            None | Some(TokenKind::Newline | TokenKind::Indent | TokenKind::Dedent)
        ),
        Some(k) => !operandus_vege(k),
    }
}

/// Zárhat-e operandust a token (név, literál, záró zárójel).
pub fn operandus_vege(k: &TokenKind) -> bool {
    matches!(
        k,
        TokenKind::Ident(_)
            | TokenKind::Atom(_)
            | TokenKind::Int(_)
            | TokenKind::Float(_)
            | TokenKind::Str(_)
            | TokenKind::Beagyazott(_)
            | TokenKind::True
            | TokenKind::False
            | TokenKind::RParen
            | TokenKind::RBracket
            | TokenKind::RBrace
    )
}

fn is_ident_start(c: char) -> bool {
    c == '_' || c.is_alphabetic()
}

fn is_ident_char(c: char) -> bool {
    c == '_' || c.is_alphanumeric()
}

#[cfg(test)]
mod tests {
    use super::*;
    use TokenKind::*;

    fn kinds(src: &str) -> Vec<TokenKind> {
        lex(src).unwrap().into_iter().map(|t| t.kind).collect()
    }

    #[test]
    fn simple_expression() {
        assert_eq!(
            kinds("x = 1 + 22 * y"),
            vec![
                Ident("x".into()),
                Assign,
                Int(1),
                Plus,
                Int(22),
                Star,
                Ident("y".into()),
                Newline,
                Eof
            ]
        );
    }

    #[test]
    fn indent_and_dedent() {
        let src = "fn f()\n    if a\n        b\n    c\nd\n";
        assert_eq!(
            kinds(src),
            vec![
                Fn, Ident("f".into()), LParen, RParen, Newline,
                Indent, If, Ident("a".into()), Newline,
                Indent, Ident("b".into()), Newline,
                Dedent, Ident("c".into()), Newline,
                Dedent, Ident("d".into()), Newline,
                Eof
            ]
        );
    }

    #[test]
    fn dedents_closed_at_eof() {
        let src = "fn f()\n    if a\n        b";
        let k = kinds(src);
        assert_eq!(&k[k.len() - 3..], &[Dedent, Dedent, Eof]);
    }

    #[test]
    fn blank_and_comment_lines_ignored() {
        let src = "a\n\n    # megjegyzés\n   \nb # sorvégi\n";
        assert_eq!(
            kinds(src),
            vec![Ident("a".into()), Newline, Ident("b".into()), Newline, Eof]
        );
    }

    #[test]
    fn newline_inside_parens_ignored() {
        let src = "f(1,\n      2)\n";
        assert_eq!(
            kinds(src),
            vec![Ident("f".into()), LParen, Int(1), Comma, Int(2), RParen, Newline, Eof]
        );
    }

    #[test]
    fn brackets() {
        assert_eq!(
            kinds("[1,\n 2]"),
            vec![LBracket, Int(1), Comma, Int(2), RBracket, Newline, Eof]
        );
        assert!(lex("(1]").is_err());
    }

    #[test]
    fn operators() {
        assert_eq!(
            kinds("-> == != <= >= < > - = =>"),
            vec![Arrow, EqEq, NotEq, Le, Ge, Lt, Gt, Minus, Assign, FatArrow, Newline, Eof]
        );
    }

    #[test]
    fn numbers() {
        assert_eq!(
            kinds("1_000 3.25 1e3 2.5e-2 7 x := 1"),
            vec![
                Int(1000),
                Float(3.25),
                Float(1000.0),
                Float(0.025),
                Int(7),
                Ident("x".into()),
                ColonAssign,
                Int(1),
                Newline,
                Eof
            ]
        );
    }

    #[test]
    fn radix_literals() {
        assert_eq!(kinds("0xFF 0b1010_1010 0o17 0xFFFFFFFFFFFFFFFF"), vec![Int(255), Int(170), Int(15), Int(-1), Newline, Eof]);
        assert!(lex("0b102").is_err());
        assert!(lex("0x").is_err());
    }

    #[test]
    fn range_tokens() {
        assert_eq!(kinds("0..10"), vec![Int(0), DotDot, Int(10), Newline, Eof]);
    }

    #[test]
    fn number_then_dot_call_is_not_float() {
        assert_eq!(kinds("1.x")[..3], [Int(1), Dot, Ident("x".into())]);
    }

    #[test]
    fn string_escapes() {
        assert_eq!(
            kinds(r#""szia\n\"világ\"""#),
            vec![Str("szia\n\"világ\"".into()), Newline, Eof]
        );
    }

    #[test]
    fn bad_dedent_is_error() {
        let err = lex("fn f()\n    a\n  b\n").unwrap_err();
        assert_eq!(err.pos, Pos::new(3, 3));
    }

    #[test]
    fn tab_is_error() {
        let err = lex("fn f()\n\ta\n").unwrap_err();
        assert!(err.msg.contains("tabulátor"));
    }

    #[test]
    fn atom_es_kettospont() {
        // atom: nem operandus után
        assert_eq!(kinds("x := :ok")[..3], [Ident("x".into()), ColonAssign, Atom("ok".into())]);
        assert_eq!(kinds("f(:a, :b)")[..6], [Ident("f".into()), LParen, Atom("a".into()), Comma, Atom("b".into()), RParen]);
        assert_eq!(kinds(":ok")[..1], [Atom("ok".into())]);
        assert_eq!(kinds("{:a: 1}")[..5], [LBrace, Atom("a".into()), Colon, Int(1), RBrace]);
        // a meglévő kettőspontok változatlanok (szóközzel és anélkül is)
        assert_eq!(kinds("b :int")[..3], [Ident("b".into()), Colon, Ident("int".into())]);
        assert_eq!(kinds("x:int")[..3], [Ident("x".into()), Colon, Ident("int".into())]);
        assert_eq!(kinds("{k:v}")[..5], [LBrace, Ident("k".into()), Colon, Ident("v".into()), RBrace]);
        assert_eq!(kinds("{\"a\":b}")[..5], [LBrace, Str("a".into()), Colon, Ident("b".into()), RBrace]);
        assert_eq!(kinds("{true:x}")[..5], [LBrace, True, Colon, Ident("x".into()), RBrace]);
        assert_eq!(kinds("[T:Szam]")[..5], [LBracket, Ident("T".into()), Colon, Ident("Szam".into()), RBracket]);
        assert_eq!(kinds("{(a, b):x}")[6..8], [Colon, Ident("x".into())]);
    }

    #[test]
    fn pipe_token() {
        assert_eq!(kinds("x |> f()")[..5], [Ident("x".into()), Pipe, Ident("f".into()), LParen, RParen]);
        assert_eq!(kinds("A | B")[..3], [Ident("A".into()), Bar, Ident("B".into())]);
    }
}
