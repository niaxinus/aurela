//! Parser: tokenek → AST. Rekurzív leszálló elemző.
//!
//! Precedencia (alacsonytól magasig):
//!   or < and < not < összehasonlítás < + - < * / % < egyoperandusú - < hívás

use crate::ast::*;
use crate::error::{CompileError, Pos, Result};
use crate::token::{Token, TokenKind};

#[cfg(test)]
pub fn parse(tokens: Vec<Token>) -> Result<Module> {
    parse_src(tokens, "")
}

/// Mint a `parse`, de a forrás szövegével: az `assert` hibaüzenete idézi a feltétel sorát.
pub fn parse_src(tokens: Vec<Token>, src: &str) -> Result<Module> {
    Parser {
        tokens,
        pos: 0,
        src_lines: src.lines().map(str::to_string).collect(),
        in_test: false,
        lambda_depth: 0,
    }
    .module()
}

struct Parser {
    tokens: Vec<Token>,
    pos: usize,
    /// a forrás sorai (az `assert` üzenetéhez); üres, ha a forrás nem ismert
    src_lines: Vec<String>,
    /// `test` blokk törzsében vagyunk: itt az `assert` utasítás
    in_test: bool,
    /// hány többsoros lambda törzsében vagyunk (ott az `assert` nem állhat)
    lambda_depth: usize,
}

impl Parser {
    // ---- segédfüggvények ----

    fn peek(&self) -> &TokenKind {
        &self.tokens[self.pos].kind
    }

    fn peek_at(&self, n: usize) -> &TokenKind {
        let i = (self.pos + n).min(self.tokens.len() - 1);
        &self.tokens[i].kind
    }

    fn cur_pos(&self) -> Pos {
        self.tokens[self.pos].pos
    }

    fn advance(&mut self) -> Token {
        let tok = self.tokens[self.pos].clone();
        if self.pos < self.tokens.len() - 1 {
            self.pos += 1;
        }
        tok
    }

    fn check(&self, kind: &TokenKind) -> bool {
        std::mem::discriminant(self.peek()) == std::mem::discriminant(kind)
    }

    fn eat(&mut self, kind: &TokenKind) -> bool {
        if self.check(kind) {
            self.advance();
            true
        } else {
            false
        }
    }

    fn expect(&mut self, kind: &TokenKind, what: &str) -> Result<Token> {
        if self.check(kind) {
            Ok(self.advance())
        } else {
            Err(self.unexpected(what))
        }
    }

    fn unexpected(&self, what: &str) -> CompileError {
        CompileError::new(
            self.cur_pos(),
            format!("várt: {}, de ez jött: {}", what, self.peek().describe()),
        )
    }

    fn ident(&mut self, what: &str) -> Result<(String, Pos)> {
        let pos = self.cur_pos();
        match self.peek().clone() {
            TokenKind::Ident(name) => {
                self.advance();
                Ok((name, pos))
            }
            _ => Err(self.unexpected(what)),
        }
    }

    // ---- legfelső szint ----

    fn module(&mut self) -> Result<Module> {
        let mut decl = None;
        let mut uses = Vec::new();
        let mut items = Vec::new();

        // az `unsafe` környezetfüggő szó: csak a fájl elején, a `module` előtt
        let mut unsafe_ = false;
        if matches!(self.peek(), TokenKind::Ident(n) if n == "unsafe") && matches!(self.peek_at(1), TokenKind::Module) {
            self.advance();
            unsafe_ = true;
        }
        if self.eat(&TokenKind::Module) {
            let (name, pos) = self.ident("modulnév")?;
            self.expect(&TokenKind::Newline, "sorvége")?;
            decl = Some((name, pos));
        }
        while self.check(&TokenKind::Use) {
            uses.push(self.use_decl()?);
        }

        loop {
            // jelölés (annotáció): `@bpf("xdp")` a következő függvényre vonatkozik
            let jeloles = if self.check(&TokenKind::At) { Some(self.jeloles()?) } else { None };
            let pos = self.cur_pos();
            let public = self.eat(&TokenKind::Pub);
            if let Some((_, jpos)) = &jeloles {
                if self.check(&TokenKind::Async) {
                    return Err(CompileError::new(self.cur_pos(), "BPF-program nem lehet async (a kernelben egy futás egy hívás)"));
                }
                if !self.check(&TokenKind::Fn) {
                    return Err(CompileError::new(*jpos, "a @bpf(...) jelölés után függvény ('fn') következik"));
                }
            }
            match self.peek() {
                TokenKind::Eof if !public => break,
                TokenKind::Fn => {
                    let mut f = self.function(public, false)?;
                    f.bpf = jeloles;
                    items.push(Item::Function(f))
                }
                TokenKind::Async => {
                    self.advance();
                    if !self.check(&TokenKind::Fn) {
                        return Err(self.unexpected("'fn' az 'async' után"));
                    }
                    items.push(Item::Function(self.function(public, true)?));
                }
                TokenKind::Record => items.push(Item::Record(self.record(public, false)?)),
                // a `packed` környezetfüggő szó: csak a `record` előtt
                TokenKind::Ident(n) if n == "packed" && matches!(self.peek_at(1), TokenKind::Record) => {
                    self.advance();
                    items.push(Item::Record(self.record(public, true)?))
                }
                TokenKind::Enum => items.push(Item::Enum(self.enum_def(public)?)),
                // az `extern` környezetfüggő szó: modulszinten, szöveg előtt
                TokenKind::Ident(n) if n == "extern" && matches!(self.peek_at(1), TokenKind::Str(_)) => {
                    if public {
                        return Err(CompileError::new(
                            pos,
                            "extern függvény nem lehet 'pub' – kifelé egy biztonságos Aurela-függvény adja tovább",
                        ));
                    }
                    items.push(Item::Extern(self.extern_decl()?));
                }
                // a `test` környezetfüggő kulcsszó: csak modulszinten, szöveg előtt az
                TokenKind::Ident(n) if n == "test" && matches!(self.peek_at(1), TokenKind::Str(_)) => {
                    if public {
                        return Err(CompileError::new(pos, "tesztblokk nem lehet 'pub'"));
                    }
                    items.push(Item::Test(self.test_block()?));
                }
                // az `init` környezetfüggő kulcsszó: modulszinten, egymagában a sorban
                TokenKind::Ident(n) if n == "init" && matches!(self.peek_at(1), TokenKind::Newline) => {
                    if public {
                        return Err(CompileError::new(pos, "az init blokk nem lehet 'pub'"));
                    }
                    self.advance();
                    let body = self.block()?;
                    items.push(Item::Init(Test { name: String::new(), body, pos }));
                }
                TokenKind::Const => {
                    self.advance();
                    let (name, npos) = self.ident("konstans neve")?;
                    let ty = if self.eat(&TokenKind::Colon) { Some(self.type_ref()?) } else { None };
                    self.expect(&TokenKind::Assign, "'=' és a konstans értéke")?;
                    let value = self.expr()?;
                    self.expect(&TokenKind::Newline, "sorvége")?;
                    items.push(Item::Const(Binding { name, ty, value, public, pos: npos }));
                }
                TokenKind::Ident(_)
                    if matches!(self.peek_at(1), TokenKind::ColonAssign | TokenKind::Colon) =>
                {
                    if public {
                        return Err(CompileError::new(
                            pos,
                            "modulváltozó nem lehet 'pub' – kívülről függvényen át érhető el, vagy legyen 'pub const'",
                        ));
                    }
                    let (name, ty, value, npos) = self.binding()?;
                    items.push(Item::Global(Binding { name, ty, value, public: false, pos: npos }));
                }
                TokenKind::Indent => {
                    return Err(CompileError::new(self.cur_pos(), "váratlan behúzás"))
                }
                TokenKind::Module | TokenKind::Use => {
                    return Err(CompileError::new(
                        self.cur_pos(),
                        "a 'module' és 'use' csak a fájl elején állhat",
                    ))
                }
                _ if public => return Err(self.unexpected("'fn', 'const' vagy 'record' a 'pub' után")),
                _ => {
                    return Err(self.unexpected("függvény ('fn'), rekord ('record'), konstans ('const') vagy modulváltozó"))
                }
            }
        }

        Ok(Module { decl, unsafe_, uses, items })
    }

    /// `extern "könyvtár" fn név(p: T, ...) [-> T]` – törzs nélkül, egy sorban
    fn extern_decl(&mut self) -> Result<Extern> {
        let pos = self.advance().pos;
        let konyvtar = match self.advance().kind {
            TokenKind::Str(s) => s,
            _ => unreachable!(),
        };
        if konyvtar.is_empty() || !konyvtar.chars().all(|c| c.is_ascii_alphanumeric() || "_-+.".contains(c)) {
            return Err(CompileError::new(pos, "az extern után a könyvtár neve jön: \"C\" (libc) vagy pl. \"z\" (libz)"));
        }
        self.expect(&TokenKind::Fn, "'fn' az extern \"...\" után")?;
        let (name, _) = self.ident("a C-függvény neve")?;
        self.expect(&TokenKind::LParen, "'('")?;
        let mut params = Vec::new();
        if !self.check(&TokenKind::RParen) {
            loop {
                let (pname, ppos) = self.ident("paraméternév")?;
                self.expect(&TokenKind::Colon, "':' és a paraméter típusa")?;
                let ty = self.type_ref()?;
                params.push(Param { name: pname, ty, pos: ppos });
                if !self.eat(&TokenKind::Comma) {
                    break;
                }
            }
        }
        self.expect(&TokenKind::RParen, "')'")?;
        let ret = if self.eat(&TokenKind::Arrow) { Some(self.type_ref()?) } else { None };
        if self.check(&TokenKind::Indent) || matches!(self.peek_at(1), TokenKind::Indent) {
            return Err(CompileError::new(pos, "az extern függvénynek nincs törzse (a C-könyvtárban van)"));
        }
        self.expect(&TokenKind::Newline, "sorvége (az extern függvénynek nincs törzse)")?;
        Ok(Extern { name, konyvtar, params, ret, pos })
    }

    /// `(név, név, …) :=` következik-e
    fn ennes_kotes_jon(&self) -> bool {
        let mut i = 1;
        loop {
            if !matches!(self.peek_at(i), TokenKind::Ident(_)) {
                return false;
            }
            i += 1;
            match self.peek_at(i) {
                TokenKind::Comma => i += 1,
                TokenKind::RParen => return i >= 4 && *self.peek_at(i + 1) == TokenKind::ColonAssign,
                _ => return false,
            }
        }
    }

    /// `$"…{kif}…"` → "…" + string(kif) + "…"
    fn beagyazott(&mut self, darabok: Vec<(bool, String, Pos)>, pos: Pos) -> Result<Expr> {
        let mut eredmeny: Option<Expr> = None;
        for (kif_e, szoveg, dpos) in darabok {
            let resz = if kif_e {
                let mut jelek = crate::lexer::lex(&szoveg).map_err(|e| CompileError::new(dpos, e.msg))?;
                // a tokenek helye a forrásbeli helyükre (a hibaüzenetekhez)
                for t in jelek.iter_mut() {
                    t.pos = Pos::new(dpos.line + t.pos.line - 1, if t.pos.line == 1 { dpos.col + t.pos.col - 1 } else { t.pos.col });
                }
                let mut p = Parser { tokens: jelek, pos: 0, src_lines: Vec::new(), in_test: false, lambda_depth: 0 };
                let e = p.expr()?;
                if !matches!(p.peek(), TokenKind::Newline | TokenKind::Eof) {
                    return Err(CompileError::new(p.cur_pos(), "a {} között egyetlen kifejezés állhat"));
                }
                let ep = e.pos;
                Expr {
                    kind: ExprKind::Call {
                        callee: Box::new(Expr { kind: ExprKind::Name("string".into()), pos: ep }),
                        args: vec![Arg { name: None, value: e }],
                    },
                    pos: ep,
                }
            } else {
                Expr { kind: ExprKind::Str(szoveg), pos: dpos }
            };
            eredmeny = Some(match eredmeny {
                None => resz,
                Some(bal) => Self::binary(BinOp::Add, bal, resz, pos),
            });
        }
        Ok(eredmeny.unwrap_or(Expr { kind: ExprKind::Str(String::new()), pos }))
    }

    /// `test "név"` + behúzott blokk
    fn test_block(&mut self) -> Result<Test> {
        let pos = self.advance().pos;
        let name = match self.advance().kind {
            TokenKind::Str(s) => s,
            _ => unreachable!(),
        };
        if name.trim().is_empty() {
            return Err(CompileError::new(pos, "a teszt neve nem lehet üres"));
        }
        self.in_test = true;
        let body = self.block();
        self.in_test = false;
        Ok(Test { name, body: body?, pos })
    }

    /// `assert kif [, "üzenet"]` – csak tesztblokkban. Sikertelenül a teszt hibával visszatér;
    /// összehasonlításnál a hibaüzenet a két oldal értékét is tartalmazza.
    fn assert_stmt(&mut self) -> Result<StmtKind> {
        let pos = self.advance().pos;
        if self.lambda_depth > 0 {
            return Err(CompileError::new(
                pos,
                "az 'assert' csak közvetlenül a tesztblokkban állhat, lambdában nem",
            ));
        }
        let cond = self.expr()?;
        let extra = if self.eat(&TokenKind::Comma) { Some(self.expr()?) } else { None };
        self.expect(&TokenKind::Newline, "sorvége")?;

        let at = |kind: ExprKind| Expr { kind, pos };
        let name = |n: &str| at(ExprKind::Name(n.to_string()));
        let call = |f: &str, arg: Expr| {
            at(ExprKind::Call { callee: Box::new(name(f)), args: vec![Arg { name: None, value: arg }] })
        };
        let concat = |l: Expr, r: Expr| Self::binary(BinOp::Add, l, r, pos);
        let text = |s: String| at(ExprKind::Str(s));

        let quoted = match self.src_lines.get(pos.line.saturating_sub(1)) {
            Some(l) => l.trim().to_string(),
            None => "assert".to_string(),
        };
        let mut msg = text(format!("{}. sor: {}", pos.line, quoted));
        if let Some(e) = extra {
            msg = concat(concat(msg, text("\n  ".into())), e);
        }

        let mut stmts = Vec::new();
        let mut failed = cond.clone();
        if let ExprKind::Binary(op, l, r) = &cond.kind {
            if matches!(op, BinOp::Eq | BinOp::Ne | BinOp::Lt | BinOp::Le | BinOp::Gt | BinOp::Ge) {
                // a két oldal egyszer értékelődik ki; a literál a helyén marad, hogy a másik
                // oldal típusa adja a környezetet (pl. `xs == []`)
                let side = |e: &Expr, var: &str, stmts: &mut Vec<Stmt>| {
                    let literal = match &e.kind {
                        ExprKind::Int(_) | ExprKind::Float(_) | ExprKind::Bool(_) | ExprKind::Str(_) => true,
                        ExprKind::Unary(UnOp::Neg, x) => matches!(x.kind, ExprKind::Int(_) | ExprKind::Float(_)),
                        ExprKind::List(xs) => xs.is_empty(),
                        ExprKind::Map(xs) => xs.is_empty(),
                        _ => false,
                    };
                    if literal {
                        return e.clone();
                    }
                    stmts.push(Stmt {
                        kind: StmtKind::Let { name: var.to_string(), ty: None, value: e.clone() },
                        pos,
                    });
                    name(var)
                };
                let lv = side(l, "__bal", &mut stmts);
                let bal_valtozo = matches!(&lv.kind, ExprKind::Name(n) if n == "__bal");
                let rv = if bal_valtozo && !matches!(side(r, "__x", &mut Vec::new()).kind, ExprKind::Name(_)) {
                    side(r, "__jobb", &mut stmts)
                } else if bal_valtozo {
                    // a jobb oldal a bal oldal típusát kapja (mint a rendes összehasonlításban):
                    // __jobb := __bal, majd __jobb = jobb oldal
                    stmts.push(Stmt {
                        kind: StmtKind::Let { name: "__jobb".into(), ty: None, value: name("__bal") },
                        pos,
                    });
                    stmts.push(Stmt { kind: StmtKind::Assign { target: name("__jobb"), value: (**r).clone() }, pos });
                    name("__jobb")
                } else {
                    side(r, "__jobb", &mut stmts)
                };
                // az üres lista / szótár literálnak magában nincs típusa: a szövege ismert
                let kiir = |e: &Expr| match &e.kind {
                    ExprKind::List(xs) if xs.is_empty() => text("[]".into()),
                    ExprKind::Map(xs) if xs.is_empty() => text("{}".into()),
                    _ => call("string", e.clone()),
                };
                msg = concat(concat(msg, text("\n  bal:  ".into())), kiir(&lv));
                msg = concat(concat(msg, text("\n  jobb: ".into())), kiir(&rv));
                failed = Self::binary(*op, lv, rv, cond.pos);
            }
        }
        let ret = Stmt { kind: StmtKind::Return(Some(call("hiba", msg))), pos };
        stmts.push(Stmt {
            kind: StmtKind::If {
                branches: vec![(at(ExprKind::Unary(UnOp::Not, Box::new(failed))), vec![ret])],
                else_body: None,
            },
            pos,
        });
        // saját blokk, hogy a segédváltozók neve ne ütközzön a következő assert-ével
        Ok(StmtKind::If { branches: vec![(at(ExprKind::Bool(true)), stmts)], else_body: None })
    }

    /// `use a.b [as x] [(nev1, nev2)]`
    fn use_decl(&mut self) -> Result<Use> {
        let pos = self.expect(&TokenKind::Use, "'use'")?.pos;
        let mut path = vec![self.ident("modulnév")?.0];
        while self.eat(&TokenKind::Dot) {
            path.push(self.ident("modulnév a '.' után")?.0);
        }
        let alias = if self.eat(&TokenKind::As) {
            Some(self.ident("álnév az 'as' után")?.0)
        } else {
            None
        };
        let mut names = Vec::new();
        if self.eat(&TokenKind::LParen) {
            loop {
                names.push(self.ident("importált név")?);
                if !self.eat(&TokenKind::Comma) {
                    break;
                }
            }
            self.expect(&TokenKind::RParen, "')'")?;
        }
        self.expect(&TokenKind::Newline, "sorvége")?;
        Ok(Use { path, alias, names, pos })
    }

    /// `nev := kif` vagy `nev: típus = kif`, sorvégével együtt.
    fn binding(&mut self) -> Result<(String, Option<TypeExpr>, Expr, Pos)> {
        let (name, pos) = self.ident("változónév")?;
        let ty = if self.eat(&TokenKind::ColonAssign) {
            None
        } else {
            self.expect(&TokenKind::Colon, "':=' vagy ':'")?;
            let t = self.type_ref()?;
            self.expect(&TokenKind::Assign, "'=' és a kezdőérték")?;
            Some(t)
        };
        let value = self.expr()?;
        let value = self.maybe_else(value)?;
        self.expect(&TokenKind::Newline, "sorvége")?;
        Ok((name, ty, value, pos))
    }

    fn function(&mut self, public: bool, is_async: bool) -> Result<Function> {
        let pos = self.expect(&TokenKind::Fn, "'fn'")?.pos;
        let (name, _) = self.ident("függvénynév")?;
        let (tipus_parameterek, megkotesek) = self.tipus_parameterek()?;
        self.expect(&TokenKind::LParen, "'('")?;
        let mut params = Vec::new();
        if !self.check(&TokenKind::RParen) {
            loop {
                let (pname, ppos) = self.ident("paraméternév")?;
                self.expect(&TokenKind::Colon, "':' és a paraméter típusa")?;
                let ty = self.type_ref()?;
                params.push(Param { name: pname, ty, pos: ppos });
                if !self.eat(&TokenKind::Comma) {
                    break;
                }
            }
        }
        self.expect(&TokenKind::RParen, "')'")?;
        let ret = if self.eat(&TokenKind::Arrow) {
            Some(self.type_ref()?)
        } else {
            None
        };
        let body = self.block()?;
        Ok(Function { name, params, ret, body, public, is_async, bpf: None, tipus_parameterek, megkotesek, pos })
    }

    /// `[T, U]` a függvény- vagy rekordnév után (generikus típusparaméterek)
    /// `[T, U: Szam]`: a típusparaméterek és a (beépített) megkötéseik
    #[allow(clippy::type_complexity)]
    fn tipus_parameterek(&mut self) -> Result<(Vec<String>, Vec<Option<(String, Pos)>>)> {
        let mut ki = Vec::new();
        let mut megk = Vec::new();
        if !self.eat(&TokenKind::LBracket) {
            return Ok((ki, megk));
        }
        loop {
            let (n, p) = self.ident("típusparaméter (pl. T)")?;
            if ki.contains(&n) {
                return Err(CompileError::new(p, format!("ismétlődő típusparaméter: '{}'", n)));
            }
            ki.push(n);
            if self.eat(&TokenKind::Colon) {
                let (m, mp) = self.ident("megkötés (Szam, Rendezheto vagy Kulcs)")?;
                if !crate::ast::MEGKOTESEK.iter().any(|(nev, _)| *nev == m) {
                    return Err(CompileError::new(
                        mp,
                        format!("ismeretlen megkötés: '{}' (létezik: Szam, Rendezheto, Kulcs)", m),
                    ));
                }
                megk.push(Some((m, mp)));
            } else {
                megk.push(None);
            }
            if !self.eat(&TokenKind::Comma) {
                break;
            }
        }
        self.expect(&TokenKind::RBracket, "']' a típusparaméterek után")?;
        Ok((ki, megk))
    }

    /// `@bpf("xdp")` + sorvége: a programtípus (horog) szövege és a jelölés helye
    fn jeloles(&mut self) -> Result<(String, Pos)> {
        let pos = self.expect(&TokenKind::At, "'@'")?.pos;
        let (nev, npos) = self.ident("a jelölés neve (pl. @bpf)")?;
        if nev != "bpf" {
            return Err(CompileError::new(npos, format!("ismeretlen jelölés: '@{}' (létezik: @bpf(\"xdp\"))", nev)));
        }
        self.expect(&TokenKind::LParen, "'(' és a BPF-program típusa, pl. @bpf(\"xdp\")")?;
        let TokenKind::Str(tipus) = self.peek().clone() else {
            return Err(self.unexpected("a BPF-program típusa szövegként, pl. \"xdp\" vagy \"tracepoint/syscalls/sys_enter_getpid\""));
        };
        self.advance();
        self.expect(&TokenKind::RParen, "')'")?;
        self.expect(&TokenKind::Newline, "sorvége a jelölés után")?;
        Ok((tipus, pos))
    }

    /// `int`, `geo.Pont`, `[int]`, `fn(int) -> bool`, `T!`, `!`
    fn type_ref(&mut self) -> Result<TypeExpr> {
        let pos = self.cur_pos();
        if self.eat(&TokenKind::Bang) {
            let hiba = self.hiba_tipus()?;
            return Ok(TypeExpr { kind: TypeExprKind::Fallible(None, hiba), pos });
        }
        let mut t = self.type_base()?;
        while self.eat(&TokenKind::Bang) {
            let hiba = self.hiba_tipus()?;
            t = TypeExpr { kind: TypeExprKind::Fallible(Some(Box::new(t)), hiba), pos };
        }
        Ok(t)
    }

    /// A `!` után közvetlenül álló típusnév a hiba típusa (`int!Hiba`, `!geo.Hiba`).
    fn hiba_tipus(&mut self) -> Result<Option<Box<TypeExpr>>> {
        if matches!(self.peek(), TokenKind::Ident(_)) {
            return Ok(Some(Box::new(self.type_base()?)));
        }
        Ok(None)
    }

    fn type_base(&mut self) -> Result<TypeExpr> {
        let pos = self.cur_pos();
        if self.eat(&TokenKind::LBrace) {
            let key = self.type_ref()?;
            self.expect(&TokenKind::Colon, "':' a kulcs- és az értéktípus között")?;
            let value = self.type_ref()?;
            self.expect(&TokenKind::RBrace, "'}'")?;
            return Ok(TypeExpr { kind: TypeExprKind::Map(Box::new(key), Box::new(value)), pos });
        }
        if self.eat(&TokenKind::Fn) {
            self.expect(&TokenKind::LParen, "'(' a paramétertípusokkal")?;
            let mut params = Vec::new();
            if !self.check(&TokenKind::RParen) {
                loop {
                    params.push(self.type_ref()?);
                    if !self.eat(&TokenKind::Comma) {
                        break;
                    }
                }
            }
            self.expect(&TokenKind::RParen, "')'")?;
            let ret = if self.eat(&TokenKind::Arrow) { Some(Box::new(self.type_ref()?)) } else { None };
            return Ok(TypeExpr { kind: TypeExprKind::Fn(params, ret), pos });
        }
        if self.eat(&TokenKind::LBracket) {
            let inner = self.type_ref()?;
            self.expect(&TokenKind::RBracket, "']'")?;
            return Ok(TypeExpr { kind: TypeExprKind::List(Box::new(inner)), pos });
        }
        if self.eat(&TokenKind::LParen) {
            let mut tagok = vec![self.type_ref()?];
            while self.eat(&TokenKind::Comma) {
                tagok.push(self.type_ref()?);
            }
            self.expect(&TokenKind::RParen, "')'")?;
            if tagok.len() < 2 {
                return Err(CompileError::new(pos, "az ennes legalább két tagú: (T, U)"));
            }
            return Ok(TypeExpr { kind: TypeExprKind::Tuple(tagok), pos });
        }
        let mut path = vec![self.ident("típusnév")?.0];
        while self.eat(&TokenKind::Dot) {
            path.push(self.ident("típusnév a '.' után")?.0);
        }
        if self.eat(&TokenKind::LBracket) {
            let mut args = vec![self.type_ref()?];
            while self.eat(&TokenKind::Comma) {
                args.push(self.type_ref()?);
            }
            self.expect(&TokenKind::RBracket, "']'")?;
            return Ok(TypeExpr { kind: TypeExprKind::Applied(path, args), pos });
        }
        Ok(TypeExpr { kind: TypeExprKind::Named(path), pos })
    }

    /// `record Nev` + behúzott `mezo: típus` sorok
    fn record(&mut self, public: bool, packed: bool) -> Result<Record> {
        let pos = self.expect(&TokenKind::Record, "'record'")?.pos;
        let (name, _) = self.ident("rekord neve")?;
        let (tipus_parameterek, megkotesek) = self.tipus_parameterek()?;
        self.expect(&TokenKind::Newline, "sorvége")?;
        if !self.eat(&TokenKind::Indent) {
            return Err(CompileError::new(self.cur_pos(), "várt: behúzott mezőlista a következő sorban"));
        }
        let mut fields = Vec::new();
        while !self.check(&TokenKind::Dedent) && !self.check(&TokenKind::Eof) {
            let (fname, fpos) = self.ident("mezőnév")?;
            self.expect(&TokenKind::Colon, "':' és a mező típusa")?;
            let ty = self.type_ref()?;
            self.expect(&TokenKind::Newline, "sorvége")?;
            fields.push(Field { name: fname, ty, pos: fpos });
        }
        self.expect(&TokenKind::Dedent, "blokk vége")?;
        Ok(Record { name, fields, public, packed, tipus_parameterek, megkotesek, pos })
    }

    /// `enum Nev` + behúzott `Valtozat` / `Valtozat(mezo: T, …)` / `Valtozat(T, …)` sorok
    fn enum_def(&mut self, public: bool) -> Result<EnumDef> {
        let pos = self.expect(&TokenKind::Enum, "'enum'")?.pos;
        let (name, _) = self.ident("a felsorolt típus neve")?;
        self.expect(&TokenKind::Newline, "sorvége")?;
        if !self.eat(&TokenKind::Indent) {
            return Err(CompileError::new(self.cur_pos(), "várt: behúzott változatlista a következő sorban"));
        }
        let mut variants = Vec::new();
        while !self.check(&TokenKind::Dedent) && !self.check(&TokenKind::Eof) {
            let (vname, vpos) = self.ident("a változat neve")?;
            let mut fields = Vec::new();
            if self.eat(&TokenKind::LParen) {
                loop {
                    let fpos = self.cur_pos();
                    let nevvel = matches!(self.peek(), TokenKind::Ident(_)) && *self.peek_at(1) == TokenKind::Colon;
                    let fname = if nevvel {
                        let (n, _) = self.ident("mezőnév")?;
                        self.expect(&TokenKind::Colon, "':'")?;
                        n
                    } else {
                        fields.len().to_string()
                    };
                    let ty = self.type_ref()?;
                    fields.push(Field { name: fname, ty, pos: fpos });
                    if !self.eat(&TokenKind::Comma) {
                        break;
                    }
                }
                self.expect(&TokenKind::RParen, "')'")?;
            }
            self.expect(&TokenKind::Newline, "sorvége")?;
            variants.push(Variant { name: vname, fields, pos: vpos });
        }
        self.expect(&TokenKind::Dedent, "blokk vége")?;
        if variants.is_empty() {
            return Err(CompileError::new(pos, "a felsorolt típusnak legalább egy változata kell"));
        }
        Ok(EnumDef { name, variants, public, pos })
    }

    /// Egy minta: `_`, literál, `Valtozat`, `Valtozat(a, _)`, `Enum.Valtozat(a)`.
    fn pattern(&mut self) -> Result<Pattern> {
        self.pattern_in(false)
    }

    /// `ennesben`: ennes-minta eleme – ott a puszta név (zárójel és pont nélkül) kötés is lehet.
    fn pattern_in(&mut self, ennesben: bool) -> Result<Pattern> {
        let pos = self.cur_pos();
        match self.peek().clone() {
            TokenKind::Ident(n) if n == "_" => {
                self.advance();
                Ok(Pattern { kind: PatternKind::Wild, pos })
            }
            TokenKind::Int(_) | TokenKind::Str(_) | TokenKind::True | TokenKind::False | TokenKind::Minus | TokenKind::Float(_) | TokenKind::Atom(_) => {
                let e = self.unary()?;
                Ok(Pattern { kind: PatternKind::Lit(e), pos })
            }
            TokenKind::LParen => {
                self.advance();
                let mut elemek = vec![self.pattern_in(true)?];
                while self.eat(&TokenKind::Comma) {
                    elemek.push(self.pattern_in(true)?);
                }
                self.expect(&TokenKind::RParen, "')' az ennes-minta végén")?;
                if elemek.len() < 2 {
                    return Err(CompileError::new(pos, "az ennes-mintának legalább két eleme kell"));
                }
                Ok(Pattern { kind: PatternKind::Tuple(elemek), pos })
            }
            TokenKind::Ident(n)
                if ennesben && !matches!(self.peek_at(1), TokenKind::LParen | TokenKind::Dot) =>
            {
                self.advance();
                Ok(Pattern { kind: PatternKind::Name(n), pos })
            }
            TokenKind::Ident(_) => {
                let mut path = vec![self.ident("változatnév")?.0];
                while self.eat(&TokenKind::Dot) {
                    path.push(self.ident("név a '.' után")?.0);
                }
                let mut binds = Vec::new();
                if self.eat(&TokenKind::LParen) {
                    if !self.check(&TokenKind::RParen) {
                        loop {
                            binds.push(self.ident("a kötött név (vagy _)")?);
                            if !self.eat(&TokenKind::Comma) {
                                break;
                            }
                        }
                    }
                    self.expect(&TokenKind::RParen, "')'")?;
                }
                Ok(Pattern { kind: PatternKind::Variant { path, binds }, pos })
            }
            _ => Err(self.unexpected("minta (változat, literál, atom, ennes vagy _)")),
        }
    }

    /// `cond` + behúzott ágak (3.5, Elixir): `feltétel => utasítás` vagy `=>` + blokk; az első
    /// igaz ág fut. A `_ =>` (vagy `true =>`) utolsó ág a különben-ág. if-láncra fordul.
    fn cond_stmt(&mut self) -> Result<StmtKind> {
        self.advance(); // cond
        self.expect(&TokenKind::Newline, "sorvége")?;
        if !self.eat(&TokenKind::Indent) {
            return Err(CompileError::new(self.cur_pos(), "várt: behúzott ágak a következő sorban"));
        }
        let mut branches: Vec<(Expr, Vec<Stmt>)> = Vec::new();
        let mut else_body: Option<Vec<Stmt>> = None;
        while !self.check(&TokenKind::Dedent) && !self.check(&TokenKind::Eof) {
            let pos = self.cur_pos();
            if else_body.is_some() {
                return Err(CompileError::new(pos, "a cond '_' (vagy 'true') ága után nem állhat több ág"));
            }
            let mindig = matches!(self.peek(), TokenKind::Ident(n) if n == "_")
                || (self.check(&TokenKind::True) && *self.peek_at(1) == TokenKind::FatArrow);
            let feltetel = if mindig {
                self.advance();
                None
            } else {
                Some(self.expr()?)
            };
            self.expect(&TokenKind::FatArrow, "'=>' a feltétel után")?;
            let body = if self.check(&TokenKind::Newline) { self.block()? } else { vec![self.statement()?] };
            match feltetel {
                Some(f) => branches.push((f, body)),
                None => else_body = Some(body),
            }
        }
        self.expect(&TokenKind::Dedent, "blokk vége")?;
        if branches.is_empty() {
            // csak `_` ág: feltétel nélkül fut
            let body = else_body.unwrap_or_default();
            let pos = self.cur_pos();
            return Ok(StmtKind::If { branches: vec![(Expr { kind: ExprKind::Bool(true), pos }, body)], else_body: None });
        }
        Ok(StmtKind::If { branches, else_body })
    }

    /// `match kif` + behúzott ágak: `minta [| minta] => utasítás` vagy `=>` + blokk
    fn match_stmt(&mut self) -> Result<StmtKind> {
        self.expect(&TokenKind::Match, "'match'")?;
        let value = self.expr()?;
        self.expect(&TokenKind::Newline, "sorvége")?;
        if !self.eat(&TokenKind::Indent) {
            return Err(CompileError::new(self.cur_pos(), "várt: behúzott ágak a következő sorban"));
        }
        let mut arms = Vec::new();
        while !self.check(&TokenKind::Dedent) && !self.check(&TokenKind::Eof) {
            let mut pats = vec![self.pattern()?];
            while self.eat(&TokenKind::Bar) {
                pats.push(self.pattern()?);
            }
            // őrfeltétel (3.5): `minta when feltétel =>`; a `when` csak itt kulcsszó
            let guard = if matches!(self.peek(), TokenKind::Ident(n) if n == "when") {
                self.advance();
                Some(self.expr()?)
            } else {
                None
            };
            self.expect(&TokenKind::FatArrow, "'=>' a minta után")?;
            let body = if self.check(&TokenKind::Newline) { self.block()? } else { vec![self.statement()?] };
            arms.push(MatchArm { patterns: pats, guard, body });
        }
        self.expect(&TokenKind::Dedent, "blokk vége")?;
        Ok(StmtKind::Match { value, arms })
    }

    /// Sorvége + behúzott utasítások + blokk vége.
    fn block(&mut self) -> Result<Vec<Stmt>> {
        self.expect(&TokenKind::Newline, "sorvége")?;
        if !self.check(&TokenKind::Indent) {
            return Err(CompileError::new(
                self.cur_pos(),
                "várt: behúzott blokk a következő sorban",
            ));
        }
        self.advance();
        let mut stmts = Vec::new();
        while !self.check(&TokenKind::Dedent) && !self.check(&TokenKind::Eof) {
            stmts.push(self.statement()?);
        }
        self.expect(&TokenKind::Dedent, "blokk vége")?;
        Ok(stmts)
    }

    // ---- utasítások ----

    fn statement(&mut self) -> Result<Stmt> {
        let pos = self.cur_pos();
        let kind = match self.peek() {
            TokenKind::If => self.if_stmt()?,
            TokenKind::Match => self.match_stmt()?,
            TokenKind::While => {
                self.advance();
                let cond = self.expr()?;
                let body = self.block()?;
                StmtKind::While { cond, body }
            }
            TokenKind::For => {
                self.advance();
                let mut vars = vec![self.ident("ciklusváltozó")?];
                if self.eat(&TokenKind::Comma) {
                    vars.push(self.ident("második ciklusváltozó")?);
                }
                self.expect(&TokenKind::In, "'in'")?;
                let iter = self.expr()?;
                let range_end = if self.eat(&TokenKind::DotDot) { Some(self.expr()?) } else { None };
                let body = self.block()?;
                StmtKind::For { vars, iter, range_end, body }
            }
            TokenKind::Break | TokenKind::Continue => {
                let is_break = self.advance().kind == TokenKind::Break;
                self.expect(&TokenKind::Newline, "sorvége")?;
                if is_break { StmtKind::Break } else { StmtKind::Continue }
            }
            TokenKind::Return => {
                self.advance();
                let value = if self.check(&TokenKind::Newline) {
                    None
                } else {
                    let e = self.expr()?;
                    Some(self.maybe_else(e)?)
                };
                self.expect(&TokenKind::Newline, "sorvége")?;
                StmtKind::Return(value)
            }
            TokenKind::Indent => {
                return Err(CompileError::new(pos, "váratlan behúzás"));
            }
            TokenKind::Ident(n) if n == "assert" && self.in_test => self.assert_stmt()?,
            // `cond` (3.5): környezetfüggő, csak utasítás elején, utána behúzott ágakkal
            TokenKind::Ident(n)
                if n == "cond"
                    && *self.peek_at(1) == TokenKind::Newline
                    && *self.peek_at(2) == TokenKind::Indent =>
            {
                return Ok(Stmt { kind: self.cond_stmt()?, pos });
            }
            TokenKind::LParen if self.ennes_kotes_jon() => {
                self.advance();
                let mut names = Vec::new();
                loop {
                    names.push(self.ident("változónév")?);
                    if !self.eat(&TokenKind::Comma) {
                        break;
                    }
                }
                self.expect(&TokenKind::RParen, "')'")?;
                self.expect(&TokenKind::ColonAssign, "':='")?;
                let value = self.expr()?;
                let value = self.maybe_else(value)?;
                self.expect(&TokenKind::Newline, "sorvége")?;
                StmtKind::LetTuple { names, value }
            }
            TokenKind::Ident(n)
                if n == "assert"
                    && matches!(
                        self.peek_at(1),
                        TokenKind::Int(_)
                            | TokenKind::Float(_)
                            | TokenKind::Str(_)
                            | TokenKind::Ident(_)
                            | TokenKind::True
                            | TokenKind::False
                            | TokenKind::Not
                    ) =>
            {
                return Err(CompileError::new(
                    pos,
                    "az 'assert' csak tesztblokkban (test \"név\") használható",
                ));
            }
            TokenKind::Ident(_)
                if matches!(self.peek_at(1), TokenKind::ColonAssign | TokenKind::Colon) =>
            {
                let (name, ty, value, _) = self.binding()?;
                StmtKind::Let { name, ty, value }
            }
            _ => {
                // átirányítás (`kif > "f"`): az utasítás eleje egy összeadás-szintű kifejezés, és
                // utána átirányító jel áll; különben innen folytatódik a teljes kifejezés
                let e = if self.check(&TokenKind::Not) {
                    self.expr()?
                } else {
                    let bal = self.pipe()?;
                    if self.atiranyito_jel().is_some() {
                        let kind = self.atiranyitas(bal)?;
                        return Ok(Stmt { kind, pos });
                    }
                    self.expr_folytat(bal)?
                };
                if self.eat(&TokenKind::Assign) {
                    let value = self.expr()?;
                    let value = self.maybe_else(value)?;
                    self.expect(&TokenKind::Newline, "sorvége")?;
                    StmtKind::Assign { target: e, value }
                } else {
                    let e = self.maybe_else(e)?;
                    self.expect(&TokenKind::Newline, "sorvége")?;
                    StmtKind::Expr(e)
                }
            }
        };
        Ok(Stmt { kind, pos })
    }

    fn if_stmt(&mut self) -> Result<StmtKind> {
        self.expect(&TokenKind::If, "'if'")?;
        let mut branches = Vec::new();
        let cond = self.expr()?;
        let body = self.block()?;
        branches.push((cond, body));
        while self.eat(&TokenKind::Elif) {
            let cond = self.expr()?;
            let body = self.block()?;
            branches.push((cond, body));
        }
        let else_body = if self.eat(&TokenKind::Else) {
            Some(self.block()?)
        } else {
            None
        };
        Ok(StmtKind::If { branches, else_body })
    }

    /// Bash-szerű átirányítás az utasítás végén: `kif > "f"`, `kif >> "f"`, `kif < "f"`,
    /// `kif 2> "f"`, `kif 2>> "f"` (több is állhat egymás után); `expr` a már elemzett,
    /// összeadás-szintű bal oldal. Kifejezés belsejében a `<` és a `>` továbbra is
    /// összehasonlítás (`x := a < b`, `if a > b`).
    fn atiranyitas(&mut self, expr: Expr) -> Result<StmtKind> {
        let mut celok = Vec::new();
        while let Some((fd, hozzafuz, hossz)) = self.atiranyito_jel() {
            let pos = self.cur_pos();
            for _ in 0..hossz {
                self.advance();
            }
            if self.check(&TokenKind::Newline) {
                return Err(CompileError::new(self.cur_pos(), "hiányzik az átirányítás célja (fájlnév)"));
            }
            let cel = self.additive()?;
            celok.push(Atiranyitas { fd, hozzafuz, cel, pos });
        }
        if !self.check(&TokenKind::Newline) {
            return Err(CompileError::new(
                self.cur_pos(),
                "az átirányítás után sorvége vagy újabb átirányítás (>, >>, <, 2>) jöhet",
            ));
        }
        self.advance();
        Ok(StmtKind::Atiranyit { expr, celok })
    }

    /// A kifejezés folytatása egy már elemzett, összeadás-szintű bal oldalról (összehasonlítás,
    /// `and`, `or`) – ugyanaz az eredmény, mint az `expr()`-é ugyanettől a tokentől.
    fn expr_folytat(&mut self, bal: Expr) -> Result<Expr> {
        let mut left = self.comparison_from(bal)?;
        while self.check(&TokenKind::And) {
            let pos = self.advance().pos;
            let right = self.not_expr()?;
            left = Self::binary(BinOp::And, left, right, pos);
        }
        while self.check(&TokenKind::Or) {
            let pos = self.advance().pos;
            let right = self.and_expr()?;
            left = Self::binary(BinOp::Or, left, right, pos);
        }
        Ok(left)
    }

    /// Átirányító jel a mostani helyen: (leíró, hozzáfűzés, tokenek száma). A `>>` két
    /// szomszédos `>`, a `2>` egy `2` és közvetlenül utána `>` (szóköz nélkül, mint a bash-ban).
    fn atiranyito_jel(&self) -> Option<(i64, bool, usize)> {
        let szomszed = |i: usize| {
            let (a, b) = (&self.tokens[(self.pos + i).min(self.tokens.len() - 1)], &self.tokens[(self.pos + i + 1).min(self.tokens.len() - 1)]);
            a.pos.line == b.pos.line && a.pos.col + 1 == b.pos.col
        };
        match self.peek() {
            TokenKind::Lt => Some((0, false, 1)),
            TokenKind::Gt => {
                let ketto = *self.peek_at(1) == TokenKind::Gt && szomszed(0);
                Some((1, ketto, if ketto { 2 } else { 1 }))
            }
            TokenKind::Int(2) if *self.peek_at(1) == TokenKind::Gt && szomszed(0) => {
                let ketto = *self.peek_at(2) == TokenKind::Gt && szomszed(1);
                Some((2, ketto, if ketto { 3 } else { 2 }))
            }
            _ => None,
        }
    }

    // ---- kifejezések ----

    fn expr(&mut self) -> Result<Expr> {
        self.or_expr()
    }

    fn binary(op: BinOp, l: Expr, r: Expr, pos: Pos) -> Expr {
        Expr { kind: ExprKind::Binary(op, Box::new(l), Box::new(r)), pos }
    }

    fn or_expr(&mut self) -> Result<Expr> {
        let mut left = self.and_expr()?;
        while self.check(&TokenKind::Or) {
            let pos = self.advance().pos;
            let right = self.and_expr()?;
            left = Self::binary(BinOp::Or, left, right, pos);
        }
        Ok(left)
    }

    fn and_expr(&mut self) -> Result<Expr> {
        let mut left = self.not_expr()?;
        while self.check(&TokenKind::And) {
            let pos = self.advance().pos;
            let right = self.not_expr()?;
            left = Self::binary(BinOp::And, left, right, pos);
        }
        Ok(left)
    }

    fn not_expr(&mut self) -> Result<Expr> {
        if self.check(&TokenKind::Not) {
            let pos = self.advance().pos;
            let inner = self.not_expr()?;
            return Ok(Expr { kind: ExprKind::Unary(UnOp::Not, Box::new(inner)), pos });
        }
        self.comparison()
    }

    fn cmp_op(&self) -> Option<BinOp> {
        Some(match self.peek() {
            TokenKind::EqEq => BinOp::Eq,
            TokenKind::NotEq => BinOp::Ne,
            TokenKind::Lt => BinOp::Lt,
            TokenKind::Le => BinOp::Le,
            TokenKind::Gt => BinOp::Gt,
            TokenKind::Ge => BinOp::Ge,
            _ => return None,
        })
    }

    fn comparison(&mut self) -> Result<Expr> {
        let left = self.pipe()?;
        self.comparison_from(left)
    }

    /// `x |> f(a)` (3.5, Elixir): a bal oldal a jobb oldali hívás első argumentuma lesz.
    /// Az összehasonlításnál erősebb, az összeadásnál gyengébb: `a + 1 |> f()` = `f(a + 1)`.
    fn pipe(&mut self) -> Result<Expr> {
        let mut left = self.additive()?;
        while self.check(&TokenKind::Pipe) {
            let pos = self.advance().pos;
            let right = self.additive()?;
            left = Self::pipe_kifejt(left, right, pos)?;
        }
        Ok(left)
    }

    /// `x |> f(a)` → `x.f(a)` (a pont-szintaxis feloldása: beépített metódus, saját függvény);
    /// `x |> m.f(a)` → `m.f(x, a)`; `x |> f` → `x.f()`; `x |> m.f` → `m.f(x)`.
    fn pipe_kifejt(left: Expr, right: Expr, pos: Pos) -> Result<Expr> {
        let lpos = left.pos;
        let elso = Arg { name: None, value: left };
        let kind = match right.kind {
            ExprKind::Call { callee, mut args } => match callee.kind {
                ExprKind::Name(n) => ExprKind::Call {
                    callee: Box::new(Expr { kind: ExprKind::Field(Box::new(elso.value), n), pos: callee.pos }),
                    args,
                },
                ExprKind::Field(..) => {
                    args.insert(0, elso);
                    ExprKind::Call { callee, args }
                }
                _ => return Err(CompileError::new(right.pos, "a '|>' jobb oldalán függvényhívás vagy függvénynév állhat")),
            },
            ExprKind::Name(n) => ExprKind::Call {
                callee: Box::new(Expr { kind: ExprKind::Field(Box::new(elso.value), n), pos: right.pos }),
                args: Vec::new(),
            },
            ExprKind::Field(..) => ExprKind::Call { callee: Box::new(right), args: vec![elso] },
            _ => return Err(CompileError::new(right.pos, "a '|>' jobb oldalán függvényhívás vagy függvénynév állhat")),
        };
        let _ = pos;
        Ok(Expr { kind, pos: lpos })
    }

    fn comparison_from(&mut self, left: Expr) -> Result<Expr> {
        if let Some(op) = self.cmp_op() {
            let pos = self.advance().pos;
            let right = self.pipe()?;
            if self.cmp_op().is_some() {
                return Err(CompileError::new(
                    self.cur_pos(),
                    "az összehasonlítások nem láncolhatók (használj 'and'-et)",
                ));
            }
            return Ok(Self::binary(op, left, right, pos));
        }
        Ok(left)
    }

    fn additive(&mut self) -> Result<Expr> {
        let mut left = self.multiplicative()?;
        loop {
            let op = match self.peek() {
                TokenKind::Plus => BinOp::Add,
                TokenKind::Minus => BinOp::Sub,
                TokenKind::PlusWrap => BinOp::WrapAdd,
                TokenKind::MinusWrap => BinOp::WrapSub,
                _ => break,
            };
            let pos = self.advance().pos;
            let right = self.multiplicative()?;
            left = Self::binary(op, left, right, pos);
        }
        Ok(left)
    }

    fn multiplicative(&mut self) -> Result<Expr> {
        let mut left = self.unary()?;
        loop {
            let op = match self.peek() {
                TokenKind::Star => BinOp::Mul,
                TokenKind::StarWrap => BinOp::WrapMul,
                TokenKind::Slash => BinOp::Div,
                TokenKind::Percent => BinOp::Mod,
                _ => break,
            };
            let pos = self.advance().pos;
            let right = self.unary()?;
            left = Self::binary(op, left, right, pos);
        }
        Ok(left)
    }

    fn unary(&mut self) -> Result<Expr> {
        if self.check(&TokenKind::Minus) {
            let pos = self.advance().pos;
            let inner = self.unary()?;
            return Ok(Expr { kind: ExprKind::Unary(UnOp::Neg, Box::new(inner)), pos });
        }
        if self.check(&TokenKind::Await) {
            let pos = self.advance().pos;
            let inner = self.unary()?;
            return Ok(Expr { kind: ExprKind::Await(Box::new(inner)), pos });
        }
        if self.check(&TokenKind::Try) {
            let pos = self.advance().pos;
            let inner = self.unary()?;
            return Ok(Expr { kind: ExprKind::Try(Box::new(inner)), pos });
        }
        self.postfix()
    }

    /// Utótagok: `.nev`, `(argumentumok)`, `[index]`, tetszőleges láncban.
    fn postfix(&mut self) -> Result<Expr> {
        let mut e = self.primary()?;
        loop {
            let pos = self.cur_pos();
            if self.eat(&TokenKind::Dot) {
                let (name, _) = self.ident("név a '.' után")?;
                e = Expr { kind: ExprKind::Field(Box::new(e), name), pos };
            } else if self.eat(&TokenKind::LParen) {
                let mut args = self.args()?;
                // záró lambda: `hivas(...) x =>` – a hívás utolsó argumentuma
                if self.lambda_starts_here(true) {
                    let value = self.lambda()?;
                    args.push(Arg { name: None, value });
                }
                e = Expr { kind: ExprKind::Call { callee: Box::new(e), args }, pos };
            } else if self.eat(&TokenKind::LBracket) {
                let index = self.expr()?;
                self.expect(&TokenKind::RBracket, "']'")?;
                e = Expr { kind: ExprKind::Index(Box::new(e), Box::new(index)), pos };
            } else {
                return Ok(e);
            }
        }
    }

    /// Utasítás végén: `else e => tartalek` vagy `else e =>` + blokk (hibakezelés).
    fn maybe_else(&mut self, value: Expr) -> Result<Expr> {
        if !self.check(&TokenKind::Else) {
            return Ok(value);
        }
        let pos = self.advance().pos;
        let err = match (self.peek().clone(), self.peek_at(1)) {
            (TokenKind::Ident(name), TokenKind::FatArrow) => {
                let p = self.advance().pos;
                Some((name, p))
            }
            _ => None,
        };
        self.expect(&TokenKind::FatArrow, "'=>' az else után (pl. else e => tartalék)")?;
        let handler = if self.check(&TokenKind::Newline) {
            let stmts = self.block()?;
            let end = Token::new(TokenKind::Newline, self.cur_pos());
            self.tokens.insert(self.pos, end);
            LambdaBody::Block(stmts)
        } else {
            LambdaBody::Expr(Box::new(self.expr()?))
        };
        Ok(Expr { kind: ExprKind::Else { value: Box::new(value), err, handler }, pos })
    }

    /// Lambda kezdődik-e az aktuális tokennél: `x =>`, `(...) =>`, vagy (záró lambdánál) `=>`.
    fn lambda_starts_here(&self, allow_bare: bool) -> bool {
        match self.peek() {
            TokenKind::FatArrow => allow_bare,
            TokenKind::Ident(_) => *self.peek_at(1) == TokenKind::FatArrow,
            TokenKind::LParen => {
                // a párját képező ')' után '=>' áll-e
                let mut depth = 0usize;
                let mut i = self.pos;
                while i < self.tokens.len() {
                    match self.tokens[i].kind {
                        TokenKind::LParen => depth += 1,
                        TokenKind::RParen => {
                            depth -= 1;
                            if depth == 0 {
                                return matches!(self.tokens.get(i + 1).map(|t| &t.kind), Some(TokenKind::FatArrow));
                            }
                        }
                        TokenKind::Newline | TokenKind::Eof => return false,
                        _ => {}
                    }
                    i += 1;
                }
                false
            }
            _ => false,
        }
    }

    /// Lambda: paraméterek, `=>`, majd kifejezés vagy (sorvége után) behúzott blokk.
    fn lambda(&mut self) -> Result<Expr> {
        let pos = self.cur_pos();
        let mut params = Vec::new();
        if let TokenKind::Ident(name) = self.peek().clone() {
            let ppos = self.advance().pos;
            params.push(LambdaParam { name, ty: None, pos: ppos });
        } else if self.eat(&TokenKind::LParen) {
            if !self.check(&TokenKind::RParen) {
                loop {
                    let (name, ppos) = self.ident("paraméternév")?;
                    let ty = if self.eat(&TokenKind::Colon) { Some(self.type_ref()?) } else { None };
                    params.push(LambdaParam { name, ty, pos: ppos });
                    if !self.eat(&TokenKind::Comma) {
                        break;
                    }
                }
            }
            self.expect(&TokenKind::RParen, "')'")?;
        }
        self.expect(&TokenKind::FatArrow, "'=>'")?;
        let body = if self.check(&TokenKind::Newline) {
            self.lambda_depth += 1;
            let stmts = self.block();
            self.lambda_depth -= 1;
            let stmts = stmts?;
            // a blokk elnyelte a tartalmazó utasítás sorvégét: pótoljuk, hogy az utasítás lezáruljon
            let end = Token::new(TokenKind::Newline, self.cur_pos());
            self.tokens.insert(self.pos, end);
            LambdaBody::Block(stmts)
        } else {
            LambdaBody::Expr(Box::new(self.expr()?))
        };
        Ok(Expr { kind: ExprKind::Lambda { params, body, is_async: false }, pos })
    }

    /// Argumentumlista a nyitó '(' után, a záró ')'-lel együtt.
    fn args(&mut self) -> Result<Vec<Arg>> {
        let mut args = Vec::new();
        if !self.check(&TokenKind::RParen) {
            loop {
                let name = match (self.peek().clone(), self.peek_at(1)) {
                    (TokenKind::Ident(n), TokenKind::Colon) => {
                        let pos = self.advance().pos;
                        self.advance(); // ':'
                        Some((n, pos))
                    }
                    _ => None,
                };
                let value = self.expr()?;
                args.push(Arg { name, value });
                if !self.eat(&TokenKind::Comma) {
                    break;
                }
            }
        }
        self.expect(&TokenKind::RParen, "')'")?;
        Ok(args)
    }

    /// `async(f, a, b)` / `async(:halasztott, f, a)` / `async(:azonnal, f)` – C++-szerű
    /// indítás (`std::async`); az `async` már elfogyott, a `(` következik.
    fn async_inditas(&mut self, pos: Pos) -> Result<Expr> {
        self.expect(&TokenKind::LParen, "'('")?;
        let mut halasztott = false;
        if let TokenKind::Atom(mod_) = self.peek().clone() {
            let mpos = self.cur_pos();
            match mod_.as_str() {
                "halasztott" => halasztott = true,
                "azonnal" => {}
                _ => {
                    return Err(CompileError::new(
                        mpos,
                        format!("ismeretlen indítási mód: :{} (lehet :azonnal vagy :halasztott)", mod_),
                    ))
                }
            }
            self.advance();
            self.expect(&TokenKind::Comma, "',' az indítási mód után")?;
        }
        let func = self.expr()?;
        let mut args = Vec::new();
        while self.eat(&TokenKind::Comma) {
            args.push(self.expr()?);
        }
        self.expect(&TokenKind::RParen, "')'")?;
        Ok(Expr { kind: ExprKind::AsyncInditas { halasztott, func: Box::new(func), args }, pos })
    }

    fn primary(&mut self) -> Result<Expr> {
        let pos = self.cur_pos();
        match self.peek().clone() {
            TokenKind::Int(v) => {
                self.advance();
                Ok(Expr { kind: ExprKind::Int(v), pos })
            }
            TokenKind::Float(v) => {
                self.advance();
                Ok(Expr { kind: ExprKind::Float(v), pos })
            }
            TokenKind::True | TokenKind::False => {
                let value = self.advance().kind == TokenKind::True;
                Ok(Expr { kind: ExprKind::Bool(value), pos })
            }
            TokenKind::Str(s) => {
                self.advance();
                Ok(Expr { kind: ExprKind::Str(s), pos })
            }
            TokenKind::Atom(nev) => {
                self.advance();
                Ok(Expr { kind: ExprKind::Atom(nev), pos })
            }
            _ if self.lambda_starts_here(false) => self.lambda(),
            // `async x => …` / `async (a, b) => …`
            TokenKind::Async => {
                self.advance();
                if !self.lambda_starts_here(false) && self.check(&TokenKind::LParen) {
                    return self.async_inditas(pos);
                }
                if !self.lambda_starts_here(false) {
                    return Err(self.unexpected("lambda az 'async' után (async x => …) vagy indítás: async(f, …)"));
                }
                let mut l = self.lambda()?;
                if let ExprKind::Lambda { is_async, .. } = &mut l.kind {
                    *is_async = true;
                }
                l.pos = pos;
                Ok(l)
            }
            TokenKind::LParen => {
                self.advance();
                let e = self.expr()?;
                if self.eat(&TokenKind::Comma) {
                    let mut elemek = vec![e];
                    loop {
                        elemek.push(self.expr()?);
                        if !self.eat(&TokenKind::Comma) {
                            break;
                        }
                    }
                    self.expect(&TokenKind::RParen, "')'")?;
                    return Ok(Expr { kind: ExprKind::Tuple(elemek), pos });
                }
                self.expect(&TokenKind::RParen, "')'")?;
                Ok(e)
            }
            TokenKind::Beagyazott(darabok) => {
                self.advance();
                self.beagyazott(darabok, pos)
            }
            TokenKind::Ident(name) => {
                self.advance();
                Ok(Expr { kind: ExprKind::Name(name), pos })
            }
            TokenKind::LBrace => {
                self.advance();
                let mut entries = Vec::new();
                if !self.check(&TokenKind::RBrace) {
                    loop {
                        let k = self.expr()?;
                        self.expect(&TokenKind::Colon, "':' a kulcs után")?;
                        let v = self.expr()?;
                        entries.push((k, v));
                        if !self.eat(&TokenKind::Comma) || self.check(&TokenKind::RBrace) {
                            break;
                        }
                    }
                }
                self.expect(&TokenKind::RBrace, "'}'")?;
                Ok(Expr { kind: ExprKind::Map(entries), pos })
            }
            TokenKind::LBracket => {
                self.advance();
                let mut items = Vec::new();
                if !self.check(&TokenKind::RBracket) {
                    loop {
                        items.push(self.expr()?);
                        if !self.eat(&TokenKind::Comma) || self.check(&TokenKind::RBracket) {
                            break;
                        }
                    }
                }
                self.expect(&TokenKind::RBracket, "']'")?;
                Ok(Expr { kind: ExprKind::List(items), pos })
            }
            _ => Err(self.unexpected("kifejezés")),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::lexer::lex;

    fn parse_src(src: &str) -> Result<Module> {
        parse(lex(src)?)
    }

    fn body_of(src: &str) -> Vec<Stmt> {
        match parse_src(src).unwrap().items.remove(0) {
            Item::Function(f) => f.body,
            other => panic!("{:?}", other),
        }
    }

    #[test]
    fn atiranyitas() {
        let body = body_of("fn f()\n    g() < \"be\" >> \"ki\" 2> \"h\"\n    x := a < b\n    a > b\n");
        let StmtKind::Atiranyit { celok, .. } = &body[0].kind else { panic!("{:?}", body[0]) };
        let jelek: Vec<(i64, bool)> = celok.iter().map(|c| (c.fd, c.hozzafuz)).collect();
        assert_eq!(jelek, vec![(0, false), (1, true), (2, false)]);
        // értékadásban összehasonlítás marad; utasításként a `>` átirányítás
        let StmtKind::Let { value, .. } = &body[1].kind else { panic!() };
        assert!(matches!(value.kind, ExprKind::Binary(BinOp::Lt, ..)));
        assert!(matches!(body[2].kind, StmtKind::Atiranyit { .. }));
        // `2 >` szóközzel nem `2>`: a `h() 2` nem kifejezés
        assert!(parse_src("fn f()\n    h() 2 > \"x\"\n").is_err());
    }

    #[test]
    fn header_and_function() {
        let p = parse_src("module main\nuse io\n\npub fn f(a: int, b: int) -> int\n    return a\n")
            .unwrap();
        assert_eq!(p.decl.unwrap().0, "main");
        assert_eq!(p.uses[0].path, vec!["io".to_string()]);
        let Item::Function(f) = &p.items[0] else { panic!() };
        assert_eq!(f.name, "f");
        assert!(f.public);
        assert_eq!(f.params.len(), 2);
        assert_eq!(f.ret.as_ref().unwrap().kind, TypeExprKind::Named(vec!["int".into()]));
    }

    #[test]
    fn use_forms() {
        let p = parse_src("use geo.vektor as v (hossz, NULLA)\nuse matek\n").unwrap();
        let u = &p.uses[0];
        assert_eq!(u.path, vec!["geo".to_string(), "vektor".to_string()]);
        assert_eq!(u.local_name(), "v");
        assert_eq!(u.names.len(), 2);
        assert_eq!(p.uses[1].local_name(), "matek");
    }

    #[test]
    fn module_level_items() {
        let p = parse_src("pub const PI = 3.14\nconst N: int = 3\nszam := 0\nfn f()\n    return\n").unwrap();
        assert!(matches!(&p.items[0], Item::Const(b) if b.public && b.name == "PI"));
        assert!(matches!(&p.items[1], Item::Const(b) if !b.public && b.ty.is_some()));
        assert!(matches!(&p.items[2], Item::Global(b) if b.name == "szam"));
        assert!(matches!(&p.items[3], Item::Function(f) if !f.public));
    }

    #[test]
    fn pub_global_is_error() {
        assert!(parse_src("pub x := 1\n").unwrap_err().msg.contains("modulváltozó"));
    }

    #[test]
    fn qualified_name_expr() {
        let body = body_of("fn f()\n    x := matek.PI\n");
        let StmtKind::Let { value, .. } = &body[0].kind else { panic!() };
        let ExprKind::Field(m, name) = &value.kind else { panic!() };
        assert_eq!(m.kind, ExprKind::Name("matek".into()));
        assert_eq!(name, "PI");
    }

    #[test]
    fn precedence() {
        let body = body_of("fn f()\n    x := 1 + 2 * 3\n");
        let StmtKind::Let { value, .. } = &body[0].kind else { panic!() };
        let ExprKind::Binary(BinOp::Add, _, rhs) = &value.kind else { panic!("{:?}", value) };
        assert!(matches!(rhs.kind, ExprKind::Binary(BinOp::Mul, _, _)));
    }

    #[test]
    fn logic_precedence() {
        let body = body_of("fn f()\n    x = not a < b and c or d\n");
        let StmtKind::Assign { value, .. } = &body[0].kind else { panic!() };
        let ExprKind::Binary(BinOp::Or, lhs, _) = &value.kind else { panic!() };
        let ExprKind::Binary(BinOp::And, nl, _) = &lhs.kind else { panic!() };
        assert!(matches!(nl.kind, ExprKind::Unary(UnOp::Not, _)));
    }

    #[test]
    fn declarations() {
        let body = body_of("fn f()\n    a := 1\n    b: float = 2.5\n    a = 3\n    c := true\n");
        assert!(matches!(&body[0].kind, StmtKind::Let { ty: None, .. }));
        let StmtKind::Let { ty: Some(t), value, .. } = &body[1].kind else { panic!() };
        assert_eq!(t.kind, TypeExprKind::Named(vec!["float".into()]));
        assert_eq!(value.kind, ExprKind::Float(2.5));
        assert!(matches!(&body[2].kind, StmtKind::Assign { .. }));
        let StmtKind::Let { value, .. } = &body[3].kind else { panic!() };
        assert_eq!(value.kind, ExprKind::Bool(true));
    }

    #[test]
    fn if_elif_else() {
        let body = body_of("fn f()\n    if a\n        x = 1\n    elif b\n        x = 2\n    else\n        x = 3\n");
        let StmtKind::If { branches, else_body } = &body[0].kind else { panic!() };
        assert_eq!(branches.len(), 2);
        assert!(else_body.is_some());
    }

    #[test]
    fn module_call() {
        let body = body_of("fn f()\n    io.print(1, 2)\n");
        let StmtKind::Expr(e) = &body[0].kind else { panic!() };
        let ExprKind::Call { callee, args } = &e.kind else { panic!() };
        let ExprKind::Field(m, name) = &callee.kind else { panic!() };
        assert_eq!(m.kind, ExprKind::Name("io".into()));
        assert_eq!(name, "print");
        assert_eq!(args.len(), 2);
    }

    #[test]
    fn records_and_lists() {
        let p = parse_src("pub record Pont\n    x: float\n    tags: [string]\nfn f()\n    p := Pont(x: 1.0, tags: [])\n    p.x = 2.0\n    xs := [1, 2, 3]\n    xs[0] = p.hossz()\n").unwrap();
        let Item::Record(r) = &p.items[0] else { panic!() };
        assert!(r.public);
        let TypeExprKind::List(inner) = &r.fields[1].ty.kind else { panic!() };
        assert_eq!(inner.kind, TypeExprKind::Named(vec!["string".into()]));
        let Item::Function(f) = &p.items[1] else { panic!() };
        let StmtKind::Let { value, .. } = &f.body[0].kind else { panic!() };
        let ExprKind::Call { args, .. } = &value.kind else { panic!() };
        assert_eq!(args[0].name.as_ref().unwrap().0, "x");
        assert!(matches!(&f.body[1].kind, StmtKind::Assign { target: Expr { kind: ExprKind::Field(..), .. }, .. }));
        assert!(matches!(&f.body[3].kind, StmtKind::Assign { target: Expr { kind: ExprKind::Index(..), .. }, .. }));
    }

    #[test]
    fn lambdas() {
        let body = body_of("fn f()\n    a := x => x * 2\n    b := (x: int, y) => x + y\n    c := () => 1\n    t: fn(int, string) -> bool = d\n");
        let StmtKind::Let { value, .. } = &body[0].kind else { panic!() };
        let ExprKind::Lambda { params, body: LambdaBody::Expr(e), .. } = &value.kind else { panic!() };
        assert_eq!(params[0].name, "x");
        assert!(matches!(e.kind, ExprKind::Binary(BinOp::Mul, _, _)));
        let StmtKind::Let { value, .. } = &body[1].kind else { panic!() };
        let ExprKind::Lambda { params, .. } = &value.kind else { panic!() };
        assert!(params[0].ty.is_some() && params[1].ty.is_none());
        let StmtKind::Let { value, .. } = &body[2].kind else { panic!() };
        assert!(matches!(&value.kind, ExprKind::Lambda { params, .. } if params.is_empty()));
        let StmtKind::Let { ty: Some(t), .. } = &body[3].kind else { panic!() };
        assert!(matches!(&t.kind, TypeExprKind::Fn(p, Some(_)) if p.len() == 2));
    }

    #[test]
    fn trailing_block_lambda() {
        let src = "fn f()\n    xs.each() x =>\n        print(x)\n        print(x)\n    utana(1) =>\n        print(2)\n    y := 3\n";
        let body = body_of(src);
        assert_eq!(body.len(), 3);
        let StmtKind::Expr(e) = &body[0].kind else { panic!() };
        let ExprKind::Call { args, .. } = &e.kind else { panic!() };
        let ExprKind::Lambda { params, body: LambdaBody::Block(b), .. } = &args[0].value.kind else { panic!() };
        assert_eq!(params.len(), 1);
        assert_eq!(b.len(), 2);
        let StmtKind::Expr(e) = &body[1].kind else { panic!() };
        let ExprKind::Call { args, .. } = &e.kind else { panic!() };
        assert_eq!(args.len(), 2);
        assert!(matches!(&body[2].kind, StmtKind::Let { .. }));
    }

    #[test]
    fn block_lambda_in_declaration() {
        let body = body_of("fn f()\n    g := (a: int, b: int) =>\n        return a + b\n    h := g(1, 2)\n");
        assert_eq!(body.len(), 2);
        let StmtKind::Let { value, .. } = &body[0].kind else { panic!() };
        assert!(matches!(&value.kind, ExprKind::Lambda { body: LambdaBody::Block(_), .. }));
    }

    #[test]
    fn async_await() {
        let p = parse_src("async fn f(x: int) -> Task[int]\n    y := await g(x) + 1\n    return y\n").unwrap();
        let Item::Function(f) = &p.items[0] else { panic!() };
        assert!(f.is_async);
        assert!(matches!(&f.ret.as_ref().unwrap().kind, TypeExprKind::Applied(p, a) if p[0] == "Task" && a.len() == 1));
        let StmtKind::Let { value, .. } = &f.body[0].kind else { panic!() };
        // az await erősebben köt, mint a +
        let ExprKind::Binary(BinOp::Add, l, _) = &value.kind else { panic!() };
        assert!(matches!(l.kind, ExprKind::Await(_)));
    }

    #[test]
    fn for_loops() {
        let body = body_of("fn f()\n    for x in xs\n        break\n    for i, x in xs\n        continue\n    for i in 0..n + 1\n        y := i\n");
        assert!(matches!(&body[0].kind, StmtKind::For { vars, range_end: None, .. } if vars.len() == 1));
        assert!(matches!(&body[1].kind, StmtKind::For { vars, .. } if vars.len() == 2));
        let StmtKind::For { range_end: Some(end), .. } = &body[2].kind else { panic!() };
        assert!(matches!(end.kind, ExprKind::Binary(BinOp::Add, _, _)));
    }

    #[test]
    fn error_handling_syntax() {
        let p = parse_src("fn f(s: string) -> int!\n    n := try g(s)\n    m := g(s) else e => 0\n    k := g(s) else =>\n        return hiba(\"x\")\n    return n\n").unwrap();
        let Item::Function(f) = &p.items[0] else { panic!() };
        assert!(matches!(&f.ret.as_ref().unwrap().kind, TypeExprKind::Fallible(Some(_), None)));
        let StmtKind::Let { value, .. } = &f.body[0].kind else { panic!() };
        assert!(matches!(value.kind, ExprKind::Try(_)));
        let StmtKind::Let { value, .. } = &f.body[1].kind else { panic!() };
        assert!(matches!(&value.kind, ExprKind::Else { err: Some(_), handler: LambdaBody::Expr(_), .. }));
        let StmtKind::Let { value, .. } = &f.body[2].kind else { panic!() };
        assert!(matches!(&value.kind, ExprKind::Else { err: None, handler: LambdaBody::Block(_), .. }));
        assert_eq!(f.body.len(), 4);
        let t = parse_src("fn f() -> !\n    return\n").unwrap();
        let Item::Function(f) = &t.items[0] else { panic!() };
        assert!(matches!(&f.ret.as_ref().unwrap().kind, TypeExprKind::Fallible(None, None)));
    }

    #[test]
    fn maps() {
        let body = body_of("fn f()\n    m: {string: [int]} = {}\n    n := {\"a\": 1,\n          \"b\": 2}\n    n[\"c\"] = 3\n");
        let StmtKind::Let { ty: Some(t), .. } = &body[0].kind else { panic!() };
        assert!(matches!(&t.kind, TypeExprKind::Map(_, v) if matches!(v.kind, TypeExprKind::List(_))));
        let StmtKind::Let { value, .. } = &body[1].kind else { panic!() };
        assert!(matches!(&value.kind, ExprKind::Map(e) if e.len() == 2));
        assert!(matches!(&body[2].kind, StmtKind::Assign { target: Expr { kind: ExprKind::Index(..), .. }, .. }));
    }

    #[test]
    fn chained_comparison_is_error() {
        assert!(parse_src("fn f()\n    x = 1 < 2 < 3\n").is_err());
    }

    #[test]
    fn missing_block_is_error() {
        let err = parse_src("fn f()\nfn g()\n    return\n").unwrap_err();
        assert!(err.msg.contains("behúzott blokk"));
    }

    #[test]
    fn pipe_kifejtes() {
        // x |> f(a) |> g() → g(f(x, a)) – pont-szintaxisként: x.f(a).g()
        let body = body_of("fn f()\n    y := x |> f(a) |> g()\n    z := x |> m.h(1)\n    w := a + 1 |> k\n");
        let StmtKind::Let { value, .. } = &body[0].kind else { panic!() };
        let ExprKind::Call { callee, args } = &value.kind else { panic!() };
        assert!(args.is_empty());
        let ExprKind::Field(belso, g) = &callee.kind else { panic!() };
        assert_eq!(g, "g");
        assert!(matches!(&belso.kind, ExprKind::Call { callee, args } if args.len() == 1 && matches!(&callee.kind, ExprKind::Field(x, f) if f == "f" && matches!(&x.kind, ExprKind::Name(n) if n == "x"))));
        // minősített: az első argumentum elé
        let StmtKind::Let { value, .. } = &body[1].kind else { panic!() };
        assert!(matches!(&value.kind, ExprKind::Call { args, .. } if args.len() == 2 && matches!(&args[0].value.kind, ExprKind::Name(n) if n == "x")));
        // az összeadás erősebb: (a + 1) |> k
        let StmtKind::Let { value, .. } = &body[2].kind else { panic!() };
        assert!(matches!(&value.kind, ExprKind::Call { callee, .. } if matches!(&callee.kind, ExprKind::Field(b, _) if matches!(b.kind, ExprKind::Binary(BinOp::Add, ..)))));
        assert!(parse_src("fn f()\n    y := x |> (a => a)\n").is_err());
    }

    #[test]
    fn async_inditas_es_lambda() {
        let body = body_of("fn f()\n    a := async(g, 1, 2)\n    b := async(:halasztott, g)\n    c := async (x: int) => x\n    d := async(x, y) => x\n");
        let StmtKind::Let { value, .. } = &body[0].kind else { panic!() };
        assert!(matches!(&value.kind, ExprKind::AsyncInditas { halasztott: false, args, .. } if args.len() == 2));
        let StmtKind::Let { value, .. } = &body[1].kind else { panic!() };
        assert!(matches!(&value.kind, ExprKind::AsyncInditas { halasztott: true, args, .. } if args.is_empty()));
        let StmtKind::Let { value, .. } = &body[2].kind else { panic!() };
        assert!(matches!(&value.kind, ExprKind::Lambda { is_async: true, .. }));
        let StmtKind::Let { value, .. } = &body[3].kind else { panic!() };
        assert!(matches!(&value.kind, ExprKind::Lambda { is_async: true, .. }));
        let err = parse_src("fn f()\n    a := async(:mindjart, g)\n").unwrap_err();
        assert!(err.msg.contains("ismeretlen indítási mód"));
    }

    #[test]
    fn ennes_minta_when_cond() {
        let body = body_of("fn f()\n    match r\n        (:ok, v) when v > 0 => return\n        (Hiba(e), _) => return\n        _ => return\n    cond\n        x < 0 => return\n        _ => return\n");
        let StmtKind::Match { arms, .. } = &body[0].kind else { panic!() };
        assert!(arms[0].guard.is_some());
        let PatternKind::Tuple(elemek) = &arms[0].patterns[0].kind else { panic!() };
        assert!(matches!(&elemek[0].kind, PatternKind::Lit(Expr { kind: ExprKind::Atom(a), .. }) if a == "ok"));
        assert!(matches!(&elemek[1].kind, PatternKind::Name(n) if n == "v"));
        let PatternKind::Tuple(elemek) = &arms[1].patterns[0].kind else { panic!() };
        assert!(matches!(&elemek[0].kind, PatternKind::Variant { .. }));
        assert!(matches!(&body[1].kind, StmtKind::If { branches, else_body: Some(_) } if branches.len() == 1));
        // a `cond` és a `when` máshol közönséges név
        body_of("fn f()\n    cond := 1\n    when := cond + 1\n");
    }
}
