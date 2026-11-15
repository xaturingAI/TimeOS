# Recipe for LinuxBase/build.sh (see its header for SRC, WORK, STAGE, CC, JOBS).
# One static binary (coreutils) with a symbolic link per program in /usr/bin.
tar -xJf "$SRC/coreutils-9.12.tar.xz"
cd coreutils-9.12
./configure --prefix=/usr --host=x86_64-linux-musl CC="$CC" LDFLAGS=-static \
    --enable-single-binary=symlinks --disable-nls --without-selinux --without-openssl \
    --disable-acl --disable-xattr --without-libgmp
make -j"$JOBS"
make install DESTDIR="$STAGE"
rm -rf "$STAGE/usr/share"
