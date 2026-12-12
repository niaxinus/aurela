#include "gpu.hpp"
#include <cstdlib>

using std::string;
using std::vector;

static const TFunction& find(const TProgram& p, const string& symbol) {
    for (auto& f : p.functions) if (f.symbol == symbol) return f;
    fprintf(stderr, "ismeretlen függvény: %s\n", symbol.c_str());
    abort();
}

const string& kernel_symbol(const TExpr& func) {
    if (func.kind == XK::Closure || func.kind == XK::FnRef) return func.s;
    fprintf(stderr, "a típusellenőrző csak lambdát és függvénynevet enged\n");
    abort();
}

void gpu_validate(const TProgram& p, const KepTabla& tabla) {
    vector<std::pair<string, std::pair<size_t, Pos>>> sites;
    for (auto& f : p.functions)
        for (auto& s : f.body)
            visit_stmt(s, [&](const TExpr& e) {
                if (e.kind == XK::Gpu) sites.push_back({kernel_symbol(*e.y), e.site});
            });
    for (auto& [symbol, mp] : sites) {
        auto [module, pos] = mp;
        const TFunction& f = find(p, symbol);
        if (f.env) {
            for (LocalId id : *f.env)
                if (f.locals[id].ty.k == TyK::Record)
                    throw ModuleError{module, CompileError(pos, "ez a függvény nem futtatható GPU-n: a lambda rekordot kap el ('" + f.locals[id].name + "')")};
        }
        Sertes s;
        if (!kep_ellenoriz(tabla, symbol, Cel::Gpu(), s)) {
            string hol = (s.pos.line != pos.line || s.modul != module) ? " (" + std::to_string(s.pos.line) + ". sor)" : "";
            throw ModuleError{module, CompileError(pos, "ez a függvény nem futtatható GPU-n: " + s.ok + hol + s.lanc_szoveg())};
        }
    }
}

// A párhuzamos listaműveletek (`par_map`, `par_filter`, `par_reduce`) ellenőrzése (a Rust `parhuzamos.rs`).
void parhuzamos_validate(const TProgram& p, const KepTabla& tabla) {
    vector<std::pair<string, std::pair<size_t, Pos>>> sites;
    for (auto& f : p.functions)
        for (auto& s : f.body)
            visit_stmt(s, [&](const TExpr& e) {
                if (e.kind == XK::ListOp && listop_parhuzamos(e.listop)) sites.push_back({kernel_symbol(*e.y), e.site});
            });
    for (auto& [symbol, mp] : sites) {
        auto [module, pos] = mp;
        Sertes s;
        if (!kep_ellenoriz(tabla, symbol, Cel::Parhuzamos(), s)) {
            string hol = (s.pos.line != pos.line || s.modul != module) ? " (" + std::to_string(s.pos.line) + ". sor)" : "";
            throw ModuleError{module, CompileError(pos, "ez a függvény nem futtatható párhuzamosan: " + s.ok + hol + s.lanc_szoveg())};
        }
    }
}

static void visit_place(const TPlace& place, const std::function<void(const TExpr&)>& f) {
    for (auto& a : place.path)
        if (a.k == AccK::Index || a.k == AccK::MapKey) visit_expr(*a.e, f);
}

void visit_stmt(const TStmt& s, const std::function<void(const TExpr&)>& f) {
    switch (s.kind) {
        case TSK::Sor: case TSK::Break: case TSK::Continue: break;
        case TSK::Store:
            visit_place(*s.place, f);
            visit_expr(*s.e, f);
            break;
        case TSK::If:
            for (auto& [c, b] : s.branches) {
                visit_expr(c, f);
                for (auto& x : b) visit_stmt(x, f);
            }
            for (auto& x : s.else_body) visit_stmt(x, f);
            break;
        case TSK::While:
            visit_expr(*s.e, f);
            for (auto& x : s.body) visit_stmt(x, f);
            break;
        case TSK::Return: if (s.has_e) visit_expr(*s.e, f); break;
        case TSK::Expr: visit_expr(*s.e, f); break;
        case TSK::Atiranyit:
            for (auto& c : s.celok) visit_expr(*c.cel, f);
            visit_stmt(*s.inner, f);
            break;
    }
}

void visit_expr(const TExpr& e, const std::function<void(const TExpr&)>& f) {
    f(e);
    auto v = [&](const TExpr& x) { visit_expr(x, f); };
    auto all = [&]() { for (auto& a : e.args) v(a); };
    switch (e.kind) {
        case XK::Int: case XK::Float: case XK::Bool: case XK::Str: case XK::Static: case XK::Local: case XK::Global: case XK::FnRef: break;
        case XK::MakeOk: if (e.x) v(*e.x); break;
        case XK::Unary: case XK::Cast: case XK::Atvalt: case XK::Print: case XK::Field: case XK::Len: case XK::Await:
        case XK::MakeErr: case XK::Try: v(*e.x); break;
        case XK::Binary: case XK::Index: case XK::MapGet: v(*e.x); v(*e.y); break;
        case XK::Call: case XK::Spawn: case XK::Builtin: case XK::RtCall: case XK::KulsoHivas: case XK::Tuple: case XK::Record:
        case XK::List: case XK::Closure: case XK::Bit: case XK::Bpf: all(); break;
        case XK::Map: for (auto& [a, b] : e.pairs) { v(a); v(b); } break;
        case XK::CallValue: v(*e.x); all(); break;
        case XK::ListOp: case XK::Gpu:
            v(*e.x); v(*e.y);
            if (e.z) v(*e.z);
            break;
        case XK::Push: visit_place(*e.place, f); v(*e.x); break;
        case XK::Pop: visit_place(*e.place, f); break;
        case XK::ListMut: all(); break;
        case XK::Else:
            v(*e.x);
            if (!e.handler.block) v(*e.handler.expr);
            else {
                for (auto& s : e.handler.stmts) visit_stmt(s, f);
                if (e.handler.last) visit_expr(*e.handler.last, f);
            }
            break;
    }
}
