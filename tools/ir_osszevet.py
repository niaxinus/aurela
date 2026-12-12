# A 3.5.0-s referencia és a build/aurela `ir` kimenetének (stdout, stderr, kilépési kód) összevetése.
# Használat: python3 -I tools/ir_osszevet.py fájl.aur...
import subprocess, sys
ref='tools/referencia/aurela-3.5.0'
same=diff=0
for f in sys.argv[1:]:
    r=subprocess.run([ref,'ir',f],capture_output=True,text=True)
    m=subprocess.run(['build/aurela','ir',f],capture_output=True,text=True)
    if (r.stdout,r.stderr,r.returncode)==(m.stdout,m.stderr,m.returncode): same+=1
    else:
        diff+=1; print('DIFF',f,r.returncode,m.returncode)
        print('  REF:',(r.stderr or r.stdout)[:150].replace('\n','|')); print('  MINE:',(m.stderr or m.stdout)[:150].replace('\n','|'))
print('same',same,'diff',diff)
