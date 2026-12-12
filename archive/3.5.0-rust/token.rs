use crate::error::Pos;

#[derive(Debug, Clone, PartialEq)]
pub enum TokenKind {
    // Literálok és nevek
    Int(i64),
    Float(f64),
    Str(String),
    /// `$"…{kif}…"`: darabok – szöveg (false) vagy kifejezés forrása (true), és a hely
    Beagyazott(Vec<(bool, String, Pos)>),
    Ident(String),
    /// `:nev` – atom (3.5): az értéke maga a neve
    Atom(String),

    // Kulcsszavak
    Module,
    Use,
    As,
    Pub,
    Const,
    Record,
    Enum,
    Match,
    Async,
    Await,
    Try,
    Fn,
    Return,
    If,
    Elif,
    Else,
    While,
    For,
    In,
    Break,
    Continue,
    True,
    False,
    And,
    Or,
    Not,

    // Operátorok és írásjelek
    Plus,
    Minus,
    Star,
    /// körbeforduló műveletek: `+%`, `-%`, `*%`
    PlusWrap,
    MinusWrap,
    StarWrap,
    Slash,
    Percent,
    EqEq,
    NotEq,
    Bang,
    Lt,
    Le,
    Gt,
    Ge,
    Assign,
    LParen,
    RParen,
    LBracket,
    RBracket,
    LBrace,
    RBrace,
    Comma,
    /// `|` – a match ágában több minta
    Bar,
    /// `|>` – pipe (3.5): `x |> f(a)` = `f(x, a)`
    Pipe,
    /// `@` – jelölés (annotáció) előtt: `@bpf("xdp")`
    At,
    Colon,
    ColonAssign,
    Dot,
    DotDot,
    Arrow,
    FatArrow,

    // Szerkezeti tokenek (behúzás alapú blokkok)
    Newline,
    Indent,
    Dedent,
    Eof,
}

impl TokenKind {
    pub fn keyword(word: &str) -> Option<TokenKind> {
        Some(match word {
            "module" => TokenKind::Module,
            "use" => TokenKind::Use,
            "as" => TokenKind::As,
            "pub" => TokenKind::Pub,
            "const" => TokenKind::Const,
            "record" => TokenKind::Record,
            "enum" => TokenKind::Enum,
            "match" => TokenKind::Match,
            "async" => TokenKind::Async,
            "await" => TokenKind::Await,
            "try" => TokenKind::Try,
            "fn" => TokenKind::Fn,
            "return" => TokenKind::Return,
            "if" => TokenKind::If,
            "elif" => TokenKind::Elif,
            "else" => TokenKind::Else,
            "while" => TokenKind::While,
            "for" => TokenKind::For,
            "in" => TokenKind::In,
            "break" => TokenKind::Break,
            "continue" => TokenKind::Continue,
            "true" => TokenKind::True,
            "false" => TokenKind::False,
            "and" => TokenKind::And,
            "or" => TokenKind::Or,
            "not" => TokenKind::Not,
            _ => return None,
        })
    }

    /// Rövid leírás hibaüzenetekhez.
    pub fn describe(&self) -> String {
        match self {
            TokenKind::Int(v) => format!("szám ({})", v),
            TokenKind::Float(v) => format!("szám ({})", v),
            TokenKind::Str(_) | TokenKind::Beagyazott(_) => "szöveg".into(),
            TokenKind::Ident(n) => format!("név ('{}')", n),
            TokenKind::Atom(n) => format!("atom (:{})", n),
            TokenKind::Newline => "sorvége".into(),
            TokenKind::Indent => "behúzás".into(),
            TokenKind::Dedent => "blokk vége".into(),
            TokenKind::Eof => "fájl vége".into(),
            other => format!("'{}'", other.symbol()),
        }
    }

    fn symbol(&self) -> &'static str {
        match self {
            TokenKind::Module => "module",
            TokenKind::Use => "use",
            TokenKind::As => "as",
            TokenKind::Pub => "pub",
            TokenKind::Const => "const",
            TokenKind::Record => "record",
            TokenKind::Enum => "enum",
            TokenKind::Match => "match",
            TokenKind::Async => "async",
            TokenKind::Await => "await",
            TokenKind::Try => "try",
            TokenKind::Fn => "fn",
            TokenKind::Return => "return",
            TokenKind::If => "if",
            TokenKind::Elif => "elif",
            TokenKind::Else => "else",
            TokenKind::While => "while",
            TokenKind::For => "for",
            TokenKind::In => "in",
            TokenKind::Break => "break",
            TokenKind::Continue => "continue",
            TokenKind::And => "and",
            TokenKind::Or => "or",
            TokenKind::Not => "not",
            TokenKind::Plus => "+",
            TokenKind::PlusWrap => "+%",
            TokenKind::MinusWrap => "-%",
            TokenKind::StarWrap => "*%",
            TokenKind::Minus => "-",
            TokenKind::Star => "*",
            TokenKind::Slash => "/",
            TokenKind::Percent => "%",
            TokenKind::EqEq => "==",
            TokenKind::NotEq => "!=",
            TokenKind::Bang => "!",
            TokenKind::Lt => "<",
            TokenKind::Le => "<=",
            TokenKind::Gt => ">",
            TokenKind::Ge => ">=",
            TokenKind::Assign => "=",
            TokenKind::LParen => "(",
            TokenKind::RParen => ")",
            TokenKind::LBracket => "[",
            TokenKind::RBracket => "]",
            TokenKind::LBrace => "{",
            TokenKind::RBrace => "}",
            TokenKind::Comma => ",",
            TokenKind::Bar => "|",
            TokenKind::Pipe => "|>",
            TokenKind::At => "@",
            TokenKind::Colon => ":",
            TokenKind::ColonAssign => ":=",
            TokenKind::True => "true",
            TokenKind::False => "false",
            TokenKind::Dot => ".",
            TokenKind::DotDot => "..",
            TokenKind::Arrow => "->",
            TokenKind::FatArrow => "=>",
            _ => "?",
        }
    }
}

#[derive(Debug, Clone, PartialEq)]
pub struct Token {
    pub kind: TokenKind,
    pub pos: Pos,
}

impl Token {
    pub fn new(kind: TokenKind, pos: Pos) -> Self {
        Token { kind, pos }
    }
}
