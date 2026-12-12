#!/bin/sh
# Az Aurela 4.0.0 fordító (C++) építése: build/aurela
cd "$(dirname "$0")" || exit 1
mkdir -p build/obj
VER=4.0.0
CXX=${CXX:-g++}
set -e
ls src/fordito/*.cpp >/dev/null 2>&1 || { echo "még nincs C++ forrás: src/fordito/ (a port folyamatban; referencia: archive/3.5.0-rust/)"; exit 1; }
for f in src/fordito/*.cpp; do
    o=build/obj/$(basename "${f%.cpp}").o
    if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ -n "$(find src/fordito -name '*.hpp' -newer "$o")" ]; then
        echo "CXX $f"; $CXX -std=c++23 -O2 -Wall -DAURELA_VERSION="\"$VER\"" -Isrc/fordito -c "$f" -o "$o" &
    fi
done
wait
$CXX -o build/aurela build/obj/*.o -lpthread
echo "kész: build/aurela"
