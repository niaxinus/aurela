#!/usr/bin/env python3
"""A typeck_*.cpp fájlokból kigyűjti a `Checker::` és `FnChecker::` metódusok deklarációit,
és beírja őket a typeck_int.hpp megfelelő jelölői közé. (A C++ osztálydeklarációhoz kell.)"""
import re, glob, sys
d = 'src/fordito/'
decl = {'Checker': [], 'FnChecker': []}
for f in sorted(glob.glob(d + 'typeck_*.cpp')):
    src = open(f).read()
    for m in re.finditer(r'^([^\n]*?)\b(FnChecker|Checker)::(\w+)\(([^{;]*?)\)\s*(const)?\s*\{', src, re.M | re.S):
        pre, cls, name, args, const = m.groups()
        pre = pre.strip()
        if pre.startswith('//') or name == cls:
            continue
        decl[cls].append(f'    {pre} {name}({" ".join(args.split())}){" const" if const else ""};')
h = open(d + 'typeck_int.hpp').read()
for cls, tag in (('Checker', 'CHECKER_DECLS'), ('FnChecker', 'FNCHECKER_DECLS')):
    h = re.sub(r'(//@%s begin\n).*?(    //@%s end)' % (tag, tag), lambda m: m.group(1) + '\n'.join(decl[cls]) + '\n' + m.group(2), h, flags=re.S)
open(d + 'typeck_int.hpp', 'w').write(h)
print({k: len(v) for k, v in decl.items()})
