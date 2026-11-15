# Recipe for LinuxBase/build.sh (see its header for SRC, WORK, STAGE, CC, JOBS).
# /usr/bin/tcc linked statically against musl, configured for a musl root:
# headers in /usr/include, start files and libc.a in /usr/lib (musl-dev),
# its own headers and libtcc1.a in /usr/lib/tcc.
#
# Two passes: the runtime objects (libtcc1.a, bcheck.o, ...) are compiled by
# the new tcc on this build machine, so the first pass points it at its own
# headers and musl's (the musl-gcc ones, same musl as musl-dev); the second
# pass rebuilds only the tcc program with the paths it has on TimeOS.
tar -xzf "$SRC/tcc-d9d02c56401e43be43760b63f7d82f771a7ed1f6.tar.gz"
cd tinycc-d9d02c5
SPECS="$(grep -o '[^ "]*musl-gcc.specs' "$(command -v musl-gcc)" | head -1)"
MUSLINC="$(grep -o -- '-isystem [^ ]*' "$SPECS" | head -1 | cut -d' ' -f2)"
[ -f "$MUSLINC/stdio.h" ] || { echo "musl headers not found ($MUSLINC)"; exit 1; }
./configure --prefix=/usr --cc="$CC" --config-musl --extra-ldflags=-static \
    --crtprefix=/usr/lib --libpaths="{B}:/usr/lib" --sysincludepaths="{B}/include:$MUSLINC"
make -j"$JOBS"
mkdir -p ../runtime
cp libtcc1.a ../runtime/
for o in *.o lib/*.o; do case "$o" in bt-*.o|bcheck.o|runmain.o|*/bt-*.o|*/bcheck.o|*/runmain.o) cp "$o" ../runtime/ ;; esac; done
./configure --prefix=/usr --cc="$CC" --config-musl --extra-ldflags=-static \
    --crtprefix=/usr/lib --libpaths="{B}:/usr/lib" --sysincludepaths="{B}/include:/usr/include"
rm -f tcc tcc.o libtcc.o
make tcc
install -D -m 755 tcc "$STAGE/usr/bin/tcc"
mkdir -p "$STAGE/usr/lib/tcc/include"
cp include/*.h "$STAGE/usr/lib/tcc/include/"
cp ../runtime/* "$STAGE/usr/lib/tcc/"
