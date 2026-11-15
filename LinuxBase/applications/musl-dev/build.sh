# Recipe for LinuxBase/build.sh (see its header for SRC, WORK, STAGE, CC, JOBS).
# /usr/include, /usr/lib/libc.a and the crt*.o start files; no shared
# library (the dynamic loader comes from TM_MUSL_LOADER).
tar -xzf "$SRC/musl-1.2.6.tar.gz"
cd musl-1.2.6
./configure --prefix=/usr --disable-shared CC=gcc
make -j"$JOBS"
make install DESTDIR="$STAGE"
mkdir -p "$STAGE/usr/share/licenses/musl"
cp COPYRIGHT "$STAGE/usr/share/licenses/musl/COPYRIGHT"
