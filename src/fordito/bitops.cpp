#include "bitops.hpp"

using std::string;
using std::vector;

string bitop_emit(BitOp op, const vector<string>& a, const std::function<string()>& fresh, string& out) {
    auto v = [&](const string& instr) -> string {
        string t = fresh();
        out += "  " + t + " = " + instr + "\n";
        return t;
    };
    switch (op) {
        case BitOp::Es: return v("and i64 " + a[0] + ", " + a[1]);
        case BitOp::Vagy: return v("or i64 " + a[0] + ", " + a[1]);
        case BitOp::Kizaro: return v("xor i64 " + a[0] + ", " + a[1]);
        case BitOp::Nem: return v("xor i64 " + a[0] + ", -1");
        case BitOp::Szamol: return v("call i64 @llvm.ctpop.i64(i64 " + a[0] + ")");
        case BitOp::Balra: case BitOp::Jobbra: case BitOp::JobbraElojeles: {
            string ok = v("icmp ult i64 " + a[1] + ", 64");
            string n = v("and i64 " + a[1] + ", 63");
            const char* instr = op == BitOp::Balra ? "shl" : op == BitOp::Jobbra ? "lshr" : "ashr";
            string s = v(string(instr) + " i64 " + a[0] + ", " + n);
            string fill;
            if (op == BitOp::JobbraElojeles) {
                string neg = v("icmp slt i64 " + a[0] + ", 0");
                fill = v("select i1 " + neg + ", i64 -1, i64 0");
            } else fill = "0";
            return v("select i1 " + ok + ", i64 " + s + ", i64 " + fill);
        }
        case BitOp::Van: {
            string ok = v("icmp ult i64 " + a[1] + ", 64");
            string n = v("and i64 " + a[1] + ", 63");
            string s = v("lshr i64 " + a[0] + ", " + n);
            string b = v("and i64 " + s + ", 1");
            string nz = v("icmp ne i64 " + b + ", 0");
            return v("select i1 " + ok + ", i1 " + nz + ", i1 false");
        }
        case BitOp::Beallit: case BitOp::Torol: case BitOp::Valt: {
            string ok = v("icmp ult i64 " + a[1] + ", 64");
            string n = v("and i64 " + a[1] + ", 63");
            string one = v("shl i64 1, " + n);
            string r;
            if (op == BitOp::Beallit) r = v("or i64 " + a[0] + ", " + one);
            else if (op == BitOp::Valt) r = v("xor i64 " + a[0] + ", " + one);
            else {
                string inv = v("xor i64 " + one + ", -1");
                r = v("and i64 " + a[0] + ", " + inv);
            }
            return v("select i1 " + ok + ", i64 " + r + ", i64 " + a[0]);
        }
        case BitOp::Maszk: {
            string ge = v("icmp sge i64 " + a[0] + ", 64");
            string le = v("icmp sle i64 " + a[0] + ", 0");
            string n = v("and i64 " + a[0] + ", 63");
            string s = v("shl i64 1, " + n);
            string m = v("sub i64 " + s + ", 1");
            string r = v("select i1 " + le + ", i64 0, i64 " + m);
            return v("select i1 " + ge + ", i64 -1, i64 " + r);
        }
        case BitOp::ForgatBalra: case BitOp::ForgatJobbra: {
            const string &x = a[0], &n = a[1], &w = a[2];
            string lo = v("icmp slt i64 " + w + ", 1");
            string w1 = v("select i1 " + lo + ", i64 1, i64 " + w);
            string hi = v("icmp sgt i64 " + w1 + ", 64");
            string wc = v("select i1 " + hi + ", i64 64, i64 " + w1);
            string is64 = v("icmp eq i64 " + wc + ", 64");
            string wm = v("and i64 " + wc + ", 63");
            string sh = v("shl i64 1, " + wm);
            string sm = v("sub i64 " + sh + ", 1");
            string mask = v("select i1 " + is64 + ", i64 -1, i64 " + sm);
            string val = v("and i64 " + x + ", " + mask);
            string k = v("srem i64 " + n + ", " + wc);
            string kneg = v("icmp slt i64 " + k + ", 0");
            string kp = v("add i64 " + k + ", " + wc);
            string k2 = v("select i1 " + kneg + ", i64 " + kp + ", i64 " + k);
            string left;
            if (op == BitOp::ForgatBalra) left = k2;
            else {
                string t = v("sub i64 " + wc + ", " + k2);
                string full = v("icmp eq i64 " + t + ", " + wc);
                left = v("select i1 " + full + ", i64 0, i64 " + t);
            }
            string l = v("shl i64 " + val + ", " + left);
            string ramt = v("sub i64 " + wc + ", " + left);
            string rok = v("icmp ult i64 " + ramt + ", 64");
            string ra = v("and i64 " + ramt + ", 63");
            string rr = v("lshr i64 " + val + ", " + ra);
            string r = v("select i1 " + rok + ", i64 " + rr + ", i64 0");
            string res = v("or i64 " + l + ", " + r);
            return v("and i64 " + res + ", " + mask);
        }
    }
    return "";
}

std::optional<std::pair<BitOp, size_t>> bitop_lookup(const string& name) {
    static const struct { const char* n; BitOp op; size_t k; } T[] = {
        {"es", BitOp::Es, 2}, {"vagy", BitOp::Vagy, 2}, {"kizaro", BitOp::Kizaro, 2}, {"nem", BitOp::Nem, 1},
        {"balra", BitOp::Balra, 2}, {"jobbra", BitOp::Jobbra, 2}, {"jobbra_elojeles", BitOp::JobbraElojeles, 2},
        {"forgat_balra", BitOp::ForgatBalra, 3}, {"forgat_jobbra", BitOp::ForgatJobbra, 3},
        {"szamol", BitOp::Szamol, 1}, {"van", BitOp::Van, 2}, {"beallit", BitOp::Beallit, 2},
        {"torol", BitOp::Torol, 2}, {"valt", BitOp::Valt, 2}, {"maszk", BitOp::Maszk, 1},
    };
    for (auto& e : T) if (name == e.n) return std::make_pair(e.op, e.k);
    return std::nullopt;
}
