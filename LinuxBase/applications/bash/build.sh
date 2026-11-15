# Recipe for LinuxBase/build.sh (see its header for SRC, WORK, STAGE, CC, JOBS).
# /usr/bin/bash, linked statically against musl, and the usual /bin/bash link.
tar -xzf "$SRC/bash-5.3.tar.gz"
cd bash-5.3
./configure --prefix=/usr --host=x86_64-linux-musl CC="$CC" \
    --enable-static-link --without-bash-malloc --disable-nls
make -j"$JOBS"
make install DESTDIR="$STAGE"
rm -rf "$STAGE/usr/share" "$STAGE/usr/include" "$STAGE/usr/lib" "$STAGE/usr/bin/bashbug"
mkdir -p "$STAGE/bin"
ln -s ../usr/bin/bash "$STAGE/bin/bash"
