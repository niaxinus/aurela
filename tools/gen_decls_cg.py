#!/usr/bin/env python3
"""A codegen_*.cpp fájlokból kigyűjti a `Codegen::` metódusok deklarációit a codegen_int.hpp jelölői közé."""
import re, glob
d = 'src/fordito/'
decl = []
for f in sorted(glob.glob(d + 'codegen_*.cpp')):
    src = open(f).read()
    for m in re.finditer(r'^([^\n]*?)\bCodegen::(\w+)\(([^{;]*?)\)\s*(const)?\s*\{', src, re.M | re.S):
        pre, name, args, const = m.groups()
        pre = pre.strip()
        if pre.startswith('//') or name == 'Codegen':
            continue
        decl.append(f'    {pre} {name}({" ".join(args.split())}){" const" if const else ""};')
h = open(d + 'codegen_int.hpp').read()
h = re.sub(r'(//@CODEGEN_DECLS begin\n).*?(    //@CODEGEN_DECLS end)', lambda m: m.group(1) + '\n'.join(decl) + '\n' + m.group(2), h, flags=re.S)
open(d + 'codegen_int.hpp', 'w').write(h)
print(len(decl))
