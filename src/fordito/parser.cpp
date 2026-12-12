#include "parser.hpp"
#include "lexer.hpp"

using std::optional;
using std::string;
using std::vector;

namespace {

Expr mk(EK k, Pos p) { Expr e; e.kind = k; e.pos = p; return e; }
Expr binary(BinOp op, Expr l, Expr r, Pos pos) {
    Expr e = mk(EK::Binary, pos);
    e.binop = op; e.x = Box<Expr>(std::move(l)); e.y = Box<Expr>(std::move(r));
    return e;
}
Expr name_expr(const string& n, Pos pos) { Expr e = mk(EK::Name, pos); e.s = n; return e; }
Expr str_expr(const string& s, Pos pos) { Expr e = mk(EK::Str, pos); e.s = s; return e; }
Expr call1(Expr callee, Expr arg, Pos pos) {
    Expr e = mk(EK::Call, pos);
    e.x = Box<Expr>(std::move(callee));
    Arg a; a.value = Box<Expr>(std::move(arg));
    e.args.push_back(std::move(a));
    return e;
}
Stmt mkstmt(SK k, Pos p) { Stmt s; s.kind = k; s.pos = p; return s; }

vector<string> lines_of(const string& src) {
    vector<string> v;
    size_t i = 0;
    while (i < src.size()) {
        size_t e = src.find('\n', i);
        size_t end = e == string::npos ? src.size() : e;
        string l = src.substr(i, end - i);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        v.push_back(std::move(l));
        if (e == string::npos) break;
        i = e + 1;
    }
    return v;
}

string trim(const string& s) {
    size_t a = 0, b = s.size();
    auto sp = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; };
    while (a < b && sp(s[a])) a++;
    while (b > a && sp(s[b - 1])) b--;
    return s.substr(a, b - a);
}

struct Parser {
    vector<Token> tokens;
    size_t p = 0;
    vector<string> src_lines;
    bool in_test = false;
    size_t lambda_depth = 0;

    // ---- segédfüggvények ----
    const TokenKind& peek() const { return tokens[p].kind; }
    const TokenKind& peek_at(size_t n) const { return tokens[std::min(p + n, tokens.size() - 1)].kind; }
    Pos cur_pos() const { return tokens[p].pos; }
    Token advance() {
        Token t = tokens[p];
        if (p < tokens.size() - 1) p++;
        return t;
    }
    bool check(TK k) const { return peek().k == k; }
    bool at1(TK k) const { return peek_at(1).k == k; }
    bool ident_is(const char* n) const { return peek().k == TK::Ident && peek().s == n; }
    bool eat(TK k) { if (check(k)) { advance(); return true; } return false; }
    Token expect(TK k, const string& what) {
        if (check(k)) return advance();
        throw unexpected(what);
    }
    CompileError unexpected(const string& what) const {
        return CompileError(cur_pos(), "várt: " + what + ", de ez jött: " + peek().describe());
    }
    NevPos ident(const string& what) {
        Pos pos = cur_pos();
        if (peek().k == TK::Ident) { string n = peek().s; advance(); return {n, pos}; }
        throw unexpected(what);
    }

    // ---- legfelső szint ----
    Module module() {
        Module m;
        if (ident_is("unsafe") && at1(TK::Module)) { advance(); m.unsafe_ = true; }
        if (eat(TK::Module)) {
            auto np = ident("modulnév");
            expect(TK::Newline, "sorvége");
            m.decl = np;
        }
        while (check(TK::Use)) m.uses.push_back(use_decl());

        for (;;) {
            optional<NevPos> jeloles;
            if (check(TK::At)) jeloles = this->jeloles();
            Pos pos = cur_pos();
            bool is_pub = eat(TK::Pub);
            if (jeloles) {
                if (check(TK::Async)) throw CompileError(cur_pos(), "BPF-program nem lehet async (a kernelben egy futás egy hívás)");
                if (!check(TK::Fn)) throw CompileError(jeloles->second, "a @bpf(...) jelölés után függvény ('fn') következik");
            }
            TK k = peek().k;
            if (k == TK::Eof && !is_pub) break;
            Item it;
            if (k == TK::Fn) {
                it.kind = IK::Function;
                it.function = function(is_pub, false);
                it.function.bpf = jeloles;
            } else if (k == TK::Async) {
                advance();
                if (!check(TK::Fn)) throw unexpected("'fn' az 'async' után");
                it.kind = IK::Function;
                it.function = function(is_pub, true);
            } else if (k == TK::Record) {
                it.kind = IK::Record; it.record = record(is_pub, false);
            } else if (ident_is("packed") && at1(TK::Record)) {
                advance();
                it.kind = IK::Record; it.record = record(is_pub, true);
            } else if (k == TK::Enum) {
                it.kind = IK::Enum; it.enum_def = enum_def(is_pub);
            } else if (ident_is("extern") && at1(TK::Str)) {
                if (is_pub) throw CompileError(pos, "extern függvény nem lehet 'pub' – kifelé egy biztonságos Aurela-függvény adja tovább");
                it.kind = IK::Extern; it.ext = extern_decl();
            } else if (ident_is("test") && at1(TK::Str)) {
                if (is_pub) throw CompileError(pos, "tesztblokk nem lehet 'pub'");
                it.kind = IK::Test; it.test = test_block();
            } else if (ident_is("init") && at1(TK::Newline)) {
                if (is_pub) throw CompileError(pos, "az init blokk nem lehet 'pub'");
                advance();
                it.kind = IK::Init;
                it.test.body = block();
                it.test.pos = pos;
            } else if (k == TK::Const) {
                advance();
                auto np = ident("konstans neve");
                optional<TypeExpr> ty;
                if (eat(TK::Colon)) ty = type_ref();
                expect(TK::Assign, "'=' és a konstans értéke");
                Expr value = expr();
                expect(TK::Newline, "sorvége");
                it.kind = IK::Const;
                it.binding = Binding{np.first, std::move(ty), std::move(value), is_pub, np.second};
            } else if (k == TK::Ident && (at1(TK::ColonAssign) || at1(TK::Colon))) {
                if (is_pub) throw CompileError(pos, "modulváltozó nem lehet 'pub' – kívülről függvényen át érhető el, vagy legyen 'pub const'");
                string name; optional<TypeExpr> ty; Expr value; Pos npos;
                binding(name, ty, value, npos);
                it.kind = IK::Global;
                it.binding = Binding{name, std::move(ty), std::move(value), false, npos};
            } else if (k == TK::Indent) {
                throw CompileError(cur_pos(), "váratlan behúzás");
            } else if (k == TK::Module || k == TK::Use) {
                throw CompileError(cur_pos(), "a 'module' és 'use' csak a fájl elején állhat");
            } else if (is_pub) {
                throw unexpected("'fn', 'const' vagy 'record' a 'pub' után");
            } else {
                throw unexpected("függvény ('fn'), rekord ('record'), konstans ('const') vagy modulváltozó");
            }
            m.items.push_back(std::move(it));
        }
        return m;
    }

    // `extern "könyvtár" fn név(p: T, ...) [-> T]` – törzs nélkül, egy sorban
    Extern extern_decl() {
        Extern x;
        x.pos = advance().pos;
        x.konyvtar = advance().kind.s;
        bool ok = !x.konyvtar.empty();
        for (unsigned char c : x.konyvtar)
            if (!(isalnum(c) || c == '_' || c == '-' || c == '+' || c == '.')) ok = false;
        if (!ok) throw CompileError(x.pos, "az extern után a könyvtár neve jön: \"C\" (libc) vagy pl. \"z\" (libz)");
        expect(TK::Fn, "'fn' az extern \"...\" után");
        x.name = ident("a C-függvény neve").first;
        expect(TK::LParen, "'('");
        if (!check(TK::RParen)) {
            do {
                auto pn = ident("paraméternév");
                expect(TK::Colon, "':' és a paraméter típusa");
                Param pr{pn.first, type_ref(), pn.second};
                x.params.push_back(std::move(pr));
            } while (eat(TK::Comma));
        }
        expect(TK::RParen, "')'");
        if (eat(TK::Arrow)) x.ret = type_ref();
        if (check(TK::Indent) || at1(TK::Indent))
            throw CompileError(x.pos, "az extern függvénynek nincs törzse (a C-könyvtárban van)");
        expect(TK::Newline, "sorvége (az extern függvénynek nincs törzse)");
        return x;
    }

    // `(név, név, …) :=` következik-e
    bool ennes_kotes_jon() const {
        size_t i = 1;
        for (;;) {
            if (peek_at(i).k != TK::Ident) return false;
            i++;
            TK k = peek_at(i).k;
            if (k == TK::Comma) i++;
            else if (k == TK::RParen) return i >= 4 && peek_at(i + 1).k == TK::ColonAssign;
            else return false;
        }
    }

    // `$"…{kif}…"` → "…" + string(kif) + "…"
    Expr beagyazott(const vector<Darab>& darabok, Pos pos) {
        optional<Expr> eredmeny;
        for (auto& d : darabok) {
            Expr resz;
            if (d.kif) {
                vector<Token> jelek;
                try { jelek = lex(d.szoveg); } catch (CompileError& e) { throw CompileError(d.pos, e.msg); }
                for (auto& t : jelek)
                    t.pos = Pos(d.pos.line + t.pos.line - 1, t.pos.line == 1 ? d.pos.col + t.pos.col - 1 : t.pos.col);
                Parser sub; sub.tokens = std::move(jelek);
                Expr e = sub.expr();
                if (!(sub.check(TK::Newline) || sub.check(TK::Eof)))
                    throw CompileError(sub.cur_pos(), "a {} között egyetlen kifejezés állhat");
                Pos ep = e.pos;
                resz = call1(name_expr("string", ep), std::move(e), ep);
            } else resz = str_expr(d.szoveg, d.pos);
            if (!eredmeny) eredmeny = std::move(resz);
            else eredmeny = binary(BinOp::Add, std::move(*eredmeny), std::move(resz), pos);
        }
        if (eredmeny) return std::move(*eredmeny);
        return str_expr("", pos);
    }

    // `test "név"` + behúzott blokk
    Test test_block() {
        Test t;
        t.pos = advance().pos;
        t.name = advance().kind.s;
        if (trim(t.name).empty()) throw CompileError(t.pos, "a teszt neve nem lehet üres");
        in_test = true;
        try { t.body = block(); } catch (...) { in_test = false; throw; }
        in_test = false;
        return t;
    }

    // `assert kif [, "üzenet"]` – csak tesztblokkban.
    Stmt assert_stmt() {
        Pos pos = advance().pos;
        if (lambda_depth > 0)
            throw CompileError(pos, "az 'assert' csak közvetlenül a tesztblokkban állhat, lambdában nem");
        Expr cond = expr();
        optional<Expr> extra;
        if (eat(TK::Comma)) extra = expr();
        expect(TK::Newline, "sorvége");

        auto nm = [&](const string& n) { return name_expr(n, pos); };
        auto call = [&](const string& f, Expr arg) { return call1(nm(f), std::move(arg), pos); };
        auto concat = [&](Expr l, Expr r) { return binary(BinOp::Add, std::move(l), std::move(r), pos); };
        auto text = [&](const string& s) { return str_expr(s, pos); };

        string quoted = "assert";
        if (pos.line >= 1 && pos.line - 1 < src_lines.size()) quoted = trim(src_lines[pos.line - 1]);
        Expr msg = text(std::to_string(pos.line) + ". sor: " + quoted);
        if (extra) msg = concat(concat(std::move(msg), text("\n  ")), std::move(*extra));

        vector<Stmt> stmts;
        Expr failed = cond;
        if (cond.kind == EK::Binary) {
            BinOp op = cond.binop;
            if (op == BinOp::Eq || op == BinOp::Ne || op == BinOp::Lt || op == BinOp::Le || op == BinOp::Gt || op == BinOp::Ge) {
                auto literal = [](const Expr& e) {
                    switch (e.kind) {
                        case EK::Int: case EK::Float: case EK::Bool: case EK::Str: return true;
                        case EK::Unary: return e.unop == UnOp::Neg && ((*e.x).kind == EK::Int || (*e.x).kind == EK::Float);
                        case EK::List: return e.list.empty();
                        case EK::Map: return e.map.empty();
                        default: return false;
                    }
                };
                auto side = [&](const Expr& e, const string& var) -> Expr {
                    if (literal(e)) return e;
                    Stmt s = mkstmt(SK::Let, pos);
                    s.name = var; s.value = Box<Expr>(e);
                    stmts.push_back(std::move(s));
                    return nm(var);
                };
                const Expr& l = *cond.x; const Expr& r = *cond.y;
                Expr lv = side(l, "__bal");
                bool bal_valtozo = lv.kind == EK::Name && lv.s == "__bal";
                Expr rv;
                if (bal_valtozo && literal(r)) {
                    rv = side(r, "__jobb");
                } else if (bal_valtozo) {
                    Stmt s = mkstmt(SK::Let, pos);
                    s.name = "__jobb"; s.value = Box<Expr>(nm("__bal"));
                    stmts.push_back(std::move(s));
                    Stmt a = mkstmt(SK::Assign, pos);
                    a.target = Box<Expr>(nm("__jobb")); a.value = Box<Expr>(r);
                    stmts.push_back(std::move(a));
                    rv = nm("__jobb");
                } else {
                    rv = side(r, "__jobb");
                }
                auto kiir = [&](const Expr& e) -> Expr {
                    if (e.kind == EK::List && e.list.empty()) return text("[]");
                    if (e.kind == EK::Map && e.map.empty()) return text("{}");
                    return call("string", e);
                };
                msg = concat(concat(std::move(msg), text("\n  bal:  ")), kiir(lv));
                msg = concat(concat(std::move(msg), text("\n  jobb: ")), kiir(rv));
                failed = binary(op, std::move(lv), std::move(rv), cond.pos);
            }
        }
        Stmt ret = mkstmt(SK::Return, pos);
        ret.value = Box<Expr>(call("hiba", std::move(msg)));
        Stmt iff = mkstmt(SK::If, pos);
        Expr neg = mk(EK::Unary, pos);
        neg.unop = UnOp::Not; neg.x = Box<Expr>(std::move(failed));
        Branch br; br.cond = std::move(neg); br.body.push_back(std::move(ret));
        iff.branches.push_back(std::move(br));
        stmts.push_back(std::move(iff));
        Stmt outer = mkstmt(SK::If, pos);
        Branch ob; ob.cond = mk(EK::Bool, pos); ob.cond.b = true; ob.body = std::move(stmts);
        outer.branches.push_back(std::move(ob));
        return outer;
    }

    // `use a.b [as x] [(nev1, nev2)]`
    Use use_decl() {
        Use u;
        u.pos = expect(TK::Use, "'use'").pos;
        u.path.push_back(ident("modulnév").first);
        while (eat(TK::Dot)) u.path.push_back(ident("modulnév a '.' után").first);
        if (eat(TK::As)) u.alias = ident("álnév az 'as' után").first;
        if (eat(TK::LParen)) {
            do { u.names.push_back(ident("importált név")); } while (eat(TK::Comma));
            expect(TK::RParen, "')'");
        }
        expect(TK::Newline, "sorvége");
        return u;
    }

    // `nev := kif` vagy `nev: típus = kif`, sorvégével együtt.
    void binding(string& name, optional<TypeExpr>& ty, Expr& value, Pos& pos) {
        auto np = ident("változónév");
        name = np.first; pos = np.second;
        if (!eat(TK::ColonAssign)) {
            expect(TK::Colon, "':=' vagy ':'");
            ty = type_ref();
            expect(TK::Assign, "'=' és a kezdőérték");
        }
        value = expr();
        value = maybe_else(std::move(value));
        expect(TK::Newline, "sorvége");
    }

    Function function(bool is_pub, bool is_async) {
        Function f;
        f.pos = expect(TK::Fn, "'fn'").pos;
        f.name = ident("függvénynév").first;
        tipus_parameterek(f.tipus_parameterek, f.megkotesek);
        expect(TK::LParen, "'('");
        if (!check(TK::RParen)) {
            do {
                auto pn = ident("paraméternév");
                expect(TK::Colon, "':' és a paraméter típusa");
                Param pr{pn.first, type_ref(), pn.second};
                f.params.push_back(std::move(pr));
            } while (eat(TK::Comma));
        }
        expect(TK::RParen, "')'");
        if (eat(TK::Arrow)) f.ret = type_ref();
        f.body = block();
        f.is_public = is_pub; f.is_async = is_async;
        return f;
    }

    // `[T, U: Szam]`: a típusparaméterek és a (beépített) megkötéseik
    void tipus_parameterek(vector<string>& ki, vector<optional<NevPos>>& megk) {
        if (!eat(TK::LBracket)) return;
        do {
            auto np = ident("típusparaméter (pl. T)");
            for (auto& x : ki) if (x == np.first) throw CompileError(np.second, "ismétlődő típusparaméter: '" + np.first + "'");
            ki.push_back(np.first);
            if (eat(TK::Colon)) {
                auto mp = ident("megkötés (Szam, Rendezheto vagy Kulcs)");
                bool van = false;
                for (auto& e : MEGKOTESEK) if (mp.first == e.first) van = true;
                if (!van) throw CompileError(mp.second, "ismeretlen megkötés: '" + mp.first + "' (létezik: Szam, Rendezheto, Kulcs)");
                megk.push_back(mp);
            } else megk.push_back(std::nullopt);
        } while (eat(TK::Comma));
        expect(TK::RBracket, "']' a típusparaméterek után");
    }

    // `@bpf("xdp")` + sorvége
    NevPos jeloles() {
        Pos pos = expect(TK::At, "'@'").pos;
        auto np = ident("a jelölés neve (pl. @bpf)");
        if (np.first != "bpf") throw CompileError(np.second, "ismeretlen jelölés: '@" + np.first + "' (létezik: @bpf(\"xdp\"))");
        expect(TK::LParen, "'(' és a BPF-program típusa, pl. @bpf(\"xdp\")");
        if (!check(TK::Str)) throw unexpected("a BPF-program típusa szövegként, pl. \"xdp\" vagy \"tracepoint/syscalls/sys_enter_getpid\"");
        string tipus = peek().s;
        advance();
        expect(TK::RParen, "')'");
        expect(TK::Newline, "sorvége a jelölés után");
        return {tipus, pos};
    }

    // `int`, `geo.Pont`, `[int]`, `fn(int) -> bool`, `T!`, `!`
    TypeExpr type_ref() {
        Pos pos = cur_pos();
        if (eat(TK::Bang)) {
            TypeExpr t; t.kind = TEK::Fallible; t.pos = pos;
            t.b = hiba_tipus();
            return t;
        }
        TypeExpr t = type_base();
        while (eat(TK::Bang)) {
            TypeExpr f; f.kind = TEK::Fallible; f.pos = pos;
            f.a = Box<TypeExpr>(std::move(t));
            f.b = hiba_tipus();
            t = std::move(f);
        }
        return t;
    }

    Box<TypeExpr> hiba_tipus() {
        if (peek().k == TK::Ident) return Box<TypeExpr>(type_base());
        return Box<TypeExpr>();
    }

    TypeExpr type_base() {
        Pos pos = cur_pos();
        TypeExpr t; t.pos = pos;
        if (eat(TK::LBrace)) {
            t.kind = TEK::Map;
            t.a = Box<TypeExpr>(type_ref());
            expect(TK::Colon, "':' a kulcs- és az értéktípus között");
            t.b = Box<TypeExpr>(type_ref());
            expect(TK::RBrace, "'}'");
            return t;
        }
        if (eat(TK::Fn)) {
            t.kind = TEK::Fn;
            expect(TK::LParen, "'(' a paramétertípusokkal");
            if (!check(TK::RParen)) { do { t.args.push_back(type_ref()); } while (eat(TK::Comma)); }
            expect(TK::RParen, "')'");
            if (eat(TK::Arrow)) t.b = Box<TypeExpr>(type_ref());
            return t;
        }
        if (eat(TK::LBracket)) {
            t.kind = TEK::List;
            t.a = Box<TypeExpr>(type_ref());
            expect(TK::RBracket, "']'");
            return t;
        }
        if (eat(TK::LParen)) {
            t.kind = TEK::Tuple;
            t.args.push_back(type_ref());
            while (eat(TK::Comma)) t.args.push_back(type_ref());
            expect(TK::RParen, "')'");
            if (t.args.size() < 2) throw CompileError(pos, "az ennes legalább két tagú: (T, U)");
            return t;
        }
        t.path.push_back(ident("típusnév").first);
        while (eat(TK::Dot)) t.path.push_back(ident("típusnév a '.' után").first);
        if (eat(TK::LBracket)) {
            t.kind = TEK::Applied;
            t.args.push_back(type_ref());
            while (eat(TK::Comma)) t.args.push_back(type_ref());
            expect(TK::RBracket, "']'");
            return t;
        }
        t.kind = TEK::Named;
        return t;
    }

    // `record Nev` + behúzott `mezo: típus` sorok
    Record record(bool is_pub, bool packed) {
        Record r;
        r.pos = expect(TK::Record, "'record'").pos;
        r.name = ident("rekord neve").first;
        tipus_parameterek(r.tipus_parameterek, r.megkotesek);
        expect(TK::Newline, "sorvége");
        if (!eat(TK::Indent)) throw CompileError(cur_pos(), "várt: behúzott mezőlista a következő sorban");
        while (!check(TK::Dedent) && !check(TK::Eof)) {
            auto fp = ident("mezőnév");
            expect(TK::Colon, "':' és a mező típusa");
            Field f{fp.first, type_ref(), fp.second};
            expect(TK::Newline, "sorvége");
            r.fields.push_back(std::move(f));
        }
        expect(TK::Dedent, "blokk vége");
        r.is_public = is_pub; r.packed = packed;
        return r;
    }

    // `enum Nev` + behúzott változatlista
    EnumDef enum_def(bool is_pub) {
        EnumDef e;
        e.pos = expect(TK::Enum, "'enum'").pos;
        e.name = ident("a felsorolt típus neve").first;
        expect(TK::Newline, "sorvége");
        if (!eat(TK::Indent)) throw CompileError(cur_pos(), "várt: behúzott változatlista a következő sorban");
        while (!check(TK::Dedent) && !check(TK::Eof)) {
            auto vp = ident("a változat neve");
            Variant v; v.name = vp.first; v.pos = vp.second;
            if (eat(TK::LParen)) {
                do {
                    Pos fpos = cur_pos();
                    bool nevvel = peek().k == TK::Ident && at1(TK::Colon);
                    string fname;
                    if (nevvel) { fname = ident("mezőnév").first; expect(TK::Colon, "':'"); }
                    else fname = std::to_string(v.fields.size());
                    Field f{fname, type_ref(), fpos};
                    v.fields.push_back(std::move(f));
                } while (eat(TK::Comma));
                expect(TK::RParen, "')'");
            }
            expect(TK::Newline, "sorvége");
            e.variants.push_back(std::move(v));
        }
        expect(TK::Dedent, "blokk vége");
        if (e.variants.empty()) throw CompileError(e.pos, "a felsorolt típusnak legalább egy változata kell");
        e.is_public = is_pub;
        return e;
    }

    Pattern pattern() { return pattern_in(false); }

    Pattern pattern_in(bool ennesben) {
        Pos pos = cur_pos();
        Pattern pt; pt.pos = pos;
        TK k = peek().k;
        if (k == TK::Ident && peek().s == "_") { advance(); pt.kind = PK::Wild; return pt; }
        if (k == TK::Int || k == TK::Str || k == TK::True || k == TK::False || k == TK::Minus || k == TK::Float || k == TK::Atom) {
            pt.kind = PK::Lit; pt.lit = Box<Expr>(unary());
            return pt;
        }
        if (k == TK::LParen) {
            advance();
            pt.kind = PK::Tuple;
            pt.elems.push_back(pattern_in(true));
            while (eat(TK::Comma)) pt.elems.push_back(pattern_in(true));
            expect(TK::RParen, "')' az ennes-minta végén");
            if (pt.elems.size() < 2) throw CompileError(pos, "az ennes-mintának legalább két eleme kell");
            return pt;
        }
        if (k == TK::Ident && ennesben && !(at1(TK::LParen) || at1(TK::Dot))) {
            pt.kind = PK::Name; pt.name = peek().s; advance();
            return pt;
        }
        if (k == TK::Ident) {
            pt.kind = PK::Variant;
            pt.path.push_back(ident("változatnév").first);
            while (eat(TK::Dot)) pt.path.push_back(ident("név a '.' után").first);
            if (eat(TK::LParen)) {
                if (!check(TK::RParen)) { do { pt.binds.push_back(ident("a kötött név (vagy _)")); } while (eat(TK::Comma)); }
                expect(TK::RParen, "')'");
            }
            return pt;
        }
        throw unexpected("minta (változat, literál, atom, ennes vagy _)");
    }

    // `cond` + behúzott ágak (3.5, Elixir)
    Stmt cond_stmt() {
        advance();
        expect(TK::Newline, "sorvége");
        if (!eat(TK::Indent)) throw CompileError(cur_pos(), "várt: behúzott ágak a következő sorban");
        Stmt s = mkstmt(SK::If, Pos());
        optional<vector<Stmt>> else_body;
        while (!check(TK::Dedent) && !check(TK::Eof)) {
            Pos pos = cur_pos();
            if (else_body) throw CompileError(pos, "a cond '_' (vagy 'true') ága után nem állhat több ág");
            bool mindig = ident_is("_") || (check(TK::True) && at1(TK::FatArrow));
            optional<Expr> feltetel;
            if (mindig) advance(); else feltetel = expr();
            expect(TK::FatArrow, "'=>' a feltétel után");
            vector<Stmt> body;
            if (check(TK::Newline)) body = block(); else body.push_back(statement());
            if (feltetel) { Branch b; b.cond = std::move(*feltetel); b.body = std::move(body); s.branches.push_back(std::move(b)); }
            else else_body = std::move(body);
        }
        expect(TK::Dedent, "blokk vége");
        if (s.branches.empty()) {
            Pos pos = cur_pos();
            Branch b; b.cond = mk(EK::Bool, pos); b.cond.b = true;
            if (else_body) b.body = std::move(*else_body);
            s.branches.push_back(std::move(b));
            return s;
        }
        s.else_body = std::move(else_body);
        return s;
    }

    // `match kif` + behúzott ágak
    Stmt match_stmt() {
        expect(TK::Match, "'match'");
        Stmt s = mkstmt(SK::Match, Pos());
        s.value = Box<Expr>(expr());
        expect(TK::Newline, "sorvége");
        if (!eat(TK::Indent)) throw CompileError(cur_pos(), "várt: behúzott ágak a következő sorban");
        while (!check(TK::Dedent) && !check(TK::Eof)) {
            MatchArm arm;
            arm.patterns.push_back(pattern());
            while (eat(TK::Bar)) arm.patterns.push_back(pattern());
            if (ident_is("when")) { advance(); arm.guard = expr(); }
            expect(TK::FatArrow, "'=>' a minta után");
            if (check(TK::Newline)) arm.body = block(); else arm.body.push_back(statement());
            s.arms.push_back(std::move(arm));
        }
        expect(TK::Dedent, "blokk vége");
        return s;
    }

    // Sorvége + behúzott utasítások + blokk vége.
    vector<Stmt> block() {
        expect(TK::Newline, "sorvége");
        if (!check(TK::Indent)) throw CompileError(cur_pos(), "várt: behúzott blokk a következő sorban");
        advance();
        vector<Stmt> stmts;
        while (!check(TK::Dedent) && !check(TK::Eof)) stmts.push_back(statement());
        expect(TK::Dedent, "blokk vége");
        return stmts;
    }

    // ---- utasítások ----
    Stmt statement() {
        Pos pos = cur_pos();
        Stmt s;
        TK k = peek().k;
        if (k == TK::If) s = if_stmt();
        else if (k == TK::Match) s = match_stmt();
        else if (k == TK::While) {
            advance();
            s = mkstmt(SK::While, pos);
            s.target = Box<Expr>(expr());
            s.body = block();
        } else if (k == TK::For) {
            advance();
            s = mkstmt(SK::For, pos);
            s.vars.push_back(ident("ciklusváltozó"));
            if (eat(TK::Comma)) s.vars.push_back(ident("második ciklusváltozó"));
            expect(TK::In, "'in'");
            s.target = Box<Expr>(expr());
            if (eat(TK::DotDot)) s.range_end = Box<Expr>(expr());
            s.body = block();
        } else if (k == TK::Break || k == TK::Continue) {
            bool is_break = advance().kind.k == TK::Break;
            expect(TK::Newline, "sorvége");
            s = mkstmt(is_break ? SK::Break : SK::Continue, pos);
        } else if (k == TK::Return) {
            advance();
            s = mkstmt(SK::Return, pos);
            if (!check(TK::Newline)) {
                Expr e = expr();
                s.value = Box<Expr>(maybe_else(std::move(e)));
            }
            expect(TK::Newline, "sorvége");
        } else if (k == TK::Indent) {
            throw CompileError(pos, "váratlan behúzás");
        } else if (ident_is("assert") && in_test) {
            s = assert_stmt();
        } else if (ident_is("cond") && at1(TK::Newline) && peek_at(2).k == TK::Indent) {
            s = cond_stmt();
            s.pos = pos;
            return s;
        } else if (k == TK::LParen && ennes_kotes_jon()) {
            advance();
            s = mkstmt(SK::LetTuple, pos);
            do { s.vars.push_back(ident("változónév")); } while (eat(TK::Comma));
            expect(TK::RParen, "')'");
            expect(TK::ColonAssign, "':='");
            Expr v = expr();
            s.value = Box<Expr>(maybe_else(std::move(v)));
            expect(TK::Newline, "sorvége");
        } else if (ident_is("assert") &&
                   (peek_at(1).k == TK::Int || peek_at(1).k == TK::Float || peek_at(1).k == TK::Str || peek_at(1).k == TK::Ident ||
                    peek_at(1).k == TK::True || peek_at(1).k == TK::False || peek_at(1).k == TK::Not)) {
            throw CompileError(pos, "az 'assert' csak tesztblokkban (test \"név\") használható");
        } else if (k == TK::Ident && (at1(TK::ColonAssign) || at1(TK::Colon))) {
            s = mkstmt(SK::Let, pos);
            Expr v; Pos np;
            binding(s.name, s.ty, v, np);
            s.value = Box<Expr>(std::move(v));
        } else {
            Expr e;
            if (check(TK::Not)) e = expr();
            else {
                Expr bal = pipe();
                if (atiranyito_jel()) {
                    Stmt a = atiranyitas(std::move(bal));
                    a.pos = pos;
                    return a;
                }
                e = expr_folytat(std::move(bal));
            }
            if (eat(TK::Assign)) {
                Expr v = expr();
                v = maybe_else(std::move(v));
                expect(TK::Newline, "sorvége");
                s = mkstmt(SK::Assign, pos);
                s.target = Box<Expr>(std::move(e));
                s.value = Box<Expr>(std::move(v));
            } else {
                e = maybe_else(std::move(e));
                expect(TK::Newline, "sorvége");
                s = mkstmt(SK::Expr, pos);
                s.value = Box<Expr>(std::move(e));
            }
        }
        s.pos = pos;
        return s;
    }

    Stmt if_stmt() {
        expect(TK::If, "'if'");
        Stmt s = mkstmt(SK::If, Pos());
        { Branch b; b.cond = expr(); b.body = block(); s.branches.push_back(std::move(b)); }
        while (eat(TK::Elif)) { Branch b; b.cond = expr(); b.body = block(); s.branches.push_back(std::move(b)); }
        if (eat(TK::Else)) s.else_body = block();
        return s;
    }

    // Bash-szerű átirányítás az utasítás végén (`kif > "f"`, `>>`, `<`, `2>`, `2>>`)
    Stmt atiranyitas(Expr e) {
        Stmt s = mkstmt(SK::Atiranyit, Pos());
        s.value = Box<Expr>(std::move(e));
        while (auto j = atiranyito_jel()) {
            auto [fd, hozzafuz, hossz] = *j;
            Pos pos = cur_pos();
            for (size_t i = 0; i < hossz; i++) advance();
            if (check(TK::Newline)) throw CompileError(cur_pos(), "hiányzik az átirányítás célja (fájlnév)");
            Atiranyitas a; a.fd = fd; a.hozzafuz = hozzafuz; a.cel = Box<Expr>(additive()); a.pos = pos;
            s.celok.push_back(std::move(a));
        }
        if (!check(TK::Newline))
            throw CompileError(cur_pos(), "az átirányítás után sorvége vagy újabb átirányítás (>, >>, <, 2>) jöhet");
        advance();
        return s;
    }

    Expr expr_folytat(Expr bal) {
        Expr left = comparison_from(std::move(bal));
        while (check(TK::And)) {
            Pos pos = advance().pos;
            Expr right = not_expr();
            left = binary(BinOp::And, std::move(left), std::move(right), pos);
        }
        while (check(TK::Or)) {
            Pos pos = advance().pos;
            Expr right = and_expr();
            left = binary(BinOp::Or, std::move(left), std::move(right), pos);
        }
        return left;
    }

    struct AtJel { int64_t fd; bool hozzafuz; size_t hossz; };
    optional<AtJel> atiranyito_jel() const {
        auto szomszed = [&](size_t i) {
            const Token& a = tokens[std::min(p + i, tokens.size() - 1)];
            const Token& b = tokens[std::min(p + i + 1, tokens.size() - 1)];
            return a.pos.line == b.pos.line && a.pos.col + 1 == b.pos.col;
        };
        const TokenKind& k = peek();
        if (k.k == TK::Lt) return AtJel{0, false, 1};
        if (k.k == TK::Gt) {
            bool ketto = at1(TK::Gt) && szomszed(0);
            return AtJel{1, ketto, ketto ? 2u : 1u};
        }
        if (k.k == TK::Int && k.i == 2 && at1(TK::Gt) && szomszed(0)) {
            bool ketto = peek_at(2).k == TK::Gt && szomszed(1);
            return AtJel{2, ketto, ketto ? 3u : 2u};
        }
        return std::nullopt;
    }

    // ---- kifejezések ----
    Expr expr() { return or_expr(); }

    Expr or_expr() {
        Expr left = and_expr();
        while (check(TK::Or)) {
            Pos pos = advance().pos;
            Expr right = and_expr();
            left = binary(BinOp::Or, std::move(left), std::move(right), pos);
        }
        return left;
    }

    Expr and_expr() {
        Expr left = not_expr();
        while (check(TK::And)) {
            Pos pos = advance().pos;
            Expr right = not_expr();
            left = binary(BinOp::And, std::move(left), std::move(right), pos);
        }
        return left;
    }

    Expr not_expr() {
        if (check(TK::Not)) {
            Pos pos = advance().pos;
            Expr inner = not_expr();
            Expr e = mk(EK::Unary, pos); e.unop = UnOp::Not; e.x = Box<Expr>(std::move(inner));
            return e;
        }
        return comparison();
    }

    optional<BinOp> cmp_op() const {
        switch (peek().k) {
            case TK::EqEq: return BinOp::Eq; case TK::NotEq: return BinOp::Ne;
            case TK::Lt: return BinOp::Lt; case TK::Le: return BinOp::Le;
            case TK::Gt: return BinOp::Gt; case TK::Ge: return BinOp::Ge;
            default: return std::nullopt;
        }
    }

    Expr comparison() { Expr l = pipe(); return comparison_from(std::move(l)); }

    // `x |> f(a)` (3.5, Elixir)
    Expr pipe() {
        Expr left = additive();
        while (check(TK::Pipe)) {
            Pos pos = advance().pos;
            Expr right = additive();
            left = pipe_kifejt(std::move(left), std::move(right), pos);
        }
        return left;
    }

    static Expr pipe_kifejt(Expr left, Expr right, Pos) {
        Pos lpos = left.pos;
        Arg elso; elso.value = Box<Expr>(std::move(left));
        Expr out = mk(EK::Call, lpos);
        auto hiba = [&]() { return CompileError(right.pos, "a '|>' jobb oldalán függvényhívás vagy függvénynév állhat"); };
        if (right.kind == EK::Call) {
            Expr& callee = *right.x;
            if (callee.kind == EK::Name) {
                Expr f = mk(EK::Field, callee.pos);
                f.x = std::move(elso.value); f.s = callee.s;
                out.x = Box<Expr>(std::move(f));
                out.args = std::move(right.args);
            } else if (callee.kind == EK::Field) {
                right.args.insert(right.args.begin(), std::move(elso));
                out.x = std::move(right.x);
                out.args = std::move(right.args);
            } else throw hiba();
        } else if (right.kind == EK::Name) {
            Expr f = mk(EK::Field, right.pos);
            f.x = std::move(elso.value); f.s = right.s;
            out.x = Box<Expr>(std::move(f));
        } else if (right.kind == EK::Field) {
            out.x = Box<Expr>(std::move(right));
            out.args.push_back(std::move(elso));
        } else throw hiba();
        return out;
    }

    Expr comparison_from(Expr left) {
        if (auto op = cmp_op()) {
            Pos pos = advance().pos;
            Expr right = pipe();
            if (cmp_op()) throw CompileError(cur_pos(), "az összehasonlítások nem láncolhatók (használj 'and'-et)");
            return binary(*op, std::move(left), std::move(right), pos);
        }
        return left;
    }

    Expr additive() {
        Expr left = multiplicative();
        for (;;) {
            BinOp op;
            switch (peek().k) {
                case TK::Plus: op = BinOp::Add; break;
                case TK::Minus: op = BinOp::Sub; break;
                case TK::PlusWrap: op = BinOp::WrapAdd; break;
                case TK::MinusWrap: op = BinOp::WrapSub; break;
                default: return left;
            }
            Pos pos = advance().pos;
            Expr right = multiplicative();
            left = binary(op, std::move(left), std::move(right), pos);
        }
    }

    Expr multiplicative() {
        Expr left = unary();
        for (;;) {
            BinOp op;
            switch (peek().k) {
                case TK::Star: op = BinOp::Mul; break;
                case TK::StarWrap: op = BinOp::WrapMul; break;
                case TK::Slash: op = BinOp::Div; break;
                case TK::Percent: op = BinOp::Mod; break;
                default: return left;
            }
            Pos pos = advance().pos;
            Expr right = unary();
            left = binary(op, std::move(left), std::move(right), pos);
        }
    }

    Expr unary() {
        TK k = peek().k;
        if (k == TK::Minus || k == TK::Await || k == TK::Try) {
            Pos pos = advance().pos;
            Expr inner = unary();
            Expr e = mk(k == TK::Minus ? EK::Unary : k == TK::Await ? EK::Await : EK::Try, pos);
            e.unop = UnOp::Neg;
            e.x = Box<Expr>(std::move(inner));
            return e;
        }
        return postfix();
    }

    // Utótagok: `.nev`, `(argumentumok)`, `[index]`, tetszőleges láncban.
    Expr postfix() {
        Expr e = primary();
        for (;;) {
            Pos pos = cur_pos();
            if (eat(TK::Dot)) {
                string name = ident("név a '.' után").first;
                Expr f = mk(EK::Field, pos); f.x = Box<Expr>(std::move(e)); f.s = name;
                e = std::move(f);
            } else if (eat(TK::LParen)) {
                vector<Arg> a = args();
                if (lambda_starts_here(true)) {
                    Arg la; la.value = Box<Expr>(lambda());
                    a.push_back(std::move(la));
                }
                Expr c = mk(EK::Call, pos); c.x = Box<Expr>(std::move(e)); c.args = std::move(a);
                e = std::move(c);
            } else if (eat(TK::LBracket)) {
                Expr index = expr();
                expect(TK::RBracket, "']'");
                Expr i = mk(EK::Index, pos); i.x = Box<Expr>(std::move(e)); i.y = Box<Expr>(std::move(index));
                e = std::move(i);
            } else return e;
        }
    }

    // Utasítás végén: `else e => tartalek` vagy `else e =>` + blokk (hibakezelés).
    Expr maybe_else(Expr value) {
        if (!check(TK::Else)) return value;
        Pos pos = advance().pos;
        Expr e = mk(EK::Else, pos);
        if (peek().k == TK::Ident && at1(TK::FatArrow)) {
            string name = peek().s;
            Pos np = advance().pos;
            e.err = NevPos{name, np};
        }
        expect(TK::FatArrow, "'=>' az else után (pl. else e => tartalék)");
        if (check(TK::Newline)) {
            e.handler.is_block = true;
            e.handler.block = block();
            tokens.insert(tokens.begin() + p, Token(TokenKind(TK::Newline), cur_pos()));
        } else {
            e.handler.expr = Box<Expr>(expr());
        }
        e.x = Box<Expr>(std::move(value));
        return e;
    }

    // Lambda kezdődik-e az aktuális tokennél: `x =>`, `(...) =>`, vagy (záró lambdánál) `=>`.
    bool lambda_starts_here(bool allow_bare) const {
        switch (peek().k) {
            case TK::FatArrow: return allow_bare;
            case TK::Ident: return at1(TK::FatArrow);
            case TK::LParen: {
                size_t depth = 0;
                for (size_t i = p; i < tokens.size(); i++) {
                    TK k = tokens[i].kind.k;
                    if (k == TK::LParen) depth++;
                    else if (k == TK::RParen) {
                        depth--;
                        if (depth == 0) return i + 1 < tokens.size() && tokens[i + 1].kind.k == TK::FatArrow;
                    } else if (k == TK::Newline || k == TK::Eof) return false;
                }
                return false;
            }
            default: return false;
        }
    }

    // Lambda: paraméterek, `=>`, majd kifejezés vagy (sorvége után) behúzott blokk.
    Expr lambda() {
        Pos pos = cur_pos();
        Expr e = mk(EK::Lambda, pos);
        if (peek().k == TK::Ident) {
            string name = peek().s;
            Pos pp = advance().pos;
            e.params.push_back(LambdaParam{name, std::nullopt, pp});
        } else if (eat(TK::LParen)) {
            if (!check(TK::RParen)) {
                do {
                    auto np = ident("paraméternév");
                    optional<TypeExpr> ty;
                    if (eat(TK::Colon)) ty = type_ref();
                    e.params.push_back(LambdaParam{np.first, std::move(ty), np.second});
                } while (eat(TK::Comma));
            }
            expect(TK::RParen, "')'");
        }
        expect(TK::FatArrow, "'=>'");
        if (check(TK::Newline)) {
            lambda_depth++;
            try { e.handler.block = block(); } catch (...) { lambda_depth--; throw; }
            lambda_depth--;
            e.handler.is_block = true;
            tokens.insert(tokens.begin() + p, Token(TokenKind(TK::Newline), cur_pos()));
        } else {
            e.handler.expr = Box<Expr>(expr());
        }
        return e;
    }

    // Argumentumlista a nyitó '(' után, a záró ')'-lel együtt.
    vector<Arg> args() {
        vector<Arg> a;
        if (!check(TK::RParen)) {
            do {
                Arg ar;
                if (peek().k == TK::Ident && at1(TK::Colon)) {
                    string n = peek().s;
                    Pos pos = advance().pos;
                    advance();
                    ar.name = NevPos{n, pos};
                }
                ar.value = Box<Expr>(expr());
                a.push_back(std::move(ar));
            } while (eat(TK::Comma));
        }
        expect(TK::RParen, "')'");
        return a;
    }

    // `async(f, a, b)` / `async(:halasztott, f, a)` / `async(:azonnal, f)`
    Expr async_inditas(Pos pos) {
        expect(TK::LParen, "'('");
        Expr e = mk(EK::AsyncInditas, pos);
        if (peek().k == TK::Atom) {
            string m = peek().s;
            Pos mpos = cur_pos();
            if (m == "halasztott") e.b = true;
            else if (m != "azonnal")
                throw CompileError(mpos, "ismeretlen indítási mód: :" + m + " (lehet :azonnal vagy :halasztott)");
            advance();
            expect(TK::Comma, "',' az indítási mód után");
        }
        e.x = Box<Expr>(expr());
        while (eat(TK::Comma)) e.list.push_back(expr());
        expect(TK::RParen, "')'");
        return e;
    }

    Expr primary() {
        Pos pos = cur_pos();
        TK k = peek().k;
        if (k == TK::Int) { Expr e = mk(EK::Int, pos); e.i = peek().i; advance(); return e; }
        if (k == TK::Float) { Expr e = mk(EK::Float, pos); e.f = peek().f; advance(); return e; }
        if (k == TK::True || k == TK::False) { Expr e = mk(EK::Bool, pos); e.b = advance().kind.k == TK::True; return e; }
        if (k == TK::Str) { Expr e = str_expr(peek().s, pos); advance(); return e; }
        if (k == TK::Atom) { Expr e = mk(EK::Atom, pos); e.s = peek().s; advance(); return e; }
        if (lambda_starts_here(false)) return lambda();
        if (k == TK::Async) {
            advance();
            if (!lambda_starts_here(false) && check(TK::LParen)) return async_inditas(pos);
            if (!lambda_starts_here(false)) throw unexpected("lambda az 'async' után (async x => …) vagy indítás: async(f, …)");
            Expr l = lambda();
            l.b = true;
            l.pos = pos;
            return l;
        }
        if (k == TK::LParen) {
            advance();
            Expr e = expr();
            if (eat(TK::Comma)) {
                Expr t = mk(EK::Tuple, pos);
                t.list.push_back(std::move(e));
                do { t.list.push_back(expr()); } while (eat(TK::Comma));
                expect(TK::RParen, "')'");
                return t;
            }
            expect(TK::RParen, "')'");
            return e;
        }
        if (k == TK::Beagyazott) {
            vector<Darab> d = peek().b;
            advance();
            return beagyazott(d, pos);
        }
        if (k == TK::Ident) { Expr e = name_expr(peek().s, pos); advance(); return e; }
        if (k == TK::LBrace) {
            advance();
            Expr m = mk(EK::Map, pos);
            if (!check(TK::RBrace)) {
                for (;;) {
                    Expr key = expr();
                    expect(TK::Colon, "':' a kulcs után");
                    Expr v = expr();
                    m.map.emplace_back(std::move(key), std::move(v));
                    if (!eat(TK::Comma) || check(TK::RBrace)) break;
                }
            }
            expect(TK::RBrace, "'}'");
            return m;
        }
        if (k == TK::LBracket) {
            advance();
            Expr l = mk(EK::List, pos);
            if (!check(TK::RBracket)) {
                for (;;) {
                    l.list.push_back(expr());
                    if (!eat(TK::Comma) || check(TK::RBracket)) break;
                }
            }
            expect(TK::RBracket, "']'");
            return l;
        }
        throw unexpected("kifejezés");
    }
};

}  // namespace

Module parse_src(vector<Token> tokens, const string& src) {
    Parser ps;
    ps.tokens = std::move(tokens);
    ps.src_lines = lines_of(src);
    return ps.module();
}
