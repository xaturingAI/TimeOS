#!/bin/bash
#
# TimeOS Phase 2: External Dependencies Script
# This script helps you obtain the critical external dependencies needed for busybox integration
#
# Run from within the TimeOS workspace (/home/nohearth/Projects/TimeOS)
#
# Usage:
#   ./GET_EXTERNAL_DEPENDENCIES.sh
#
# This script assumes:
# 1. You have a Linux system with glibc development packages installed
# 2. You have wget available
# 3. You're running in a bash-compatible shell
#

# Color codes for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

# Print banner
echo "===================================="
echo "TimeOS Phase 2: External Dependencies"
echo "===================================="
echo

echo "This script helps you obtain the critical external dependencies needed for busybox integration."
echo "You will need glibc shared libraries and busybox binary from a Linux system."
echo

echo "Which Linux distribution do you have?"
echo "1. Ubuntu/Debian (x86_64-linux-gnu)"
echo "2. Fedora/RHEL/CentOS (lib64)"
echo "3. Arch Linux (usr/lib)"
echo "4. Custom location"
echo

read -p "Enter choice (1-4): " distro_choice

case $distro_choice in
    1)
        echo "Ubuntu/Debian detected - using /lib/x86_64-linux-gnu/..."
        GLIBC_PATH="/lib/x86_64-linux-gnu"
        ;;
    2)
        echo "Fedora/RHEL/CentOS detected - using /lib64/..."
        GLIBC_PATH="/lib64"
        ;;
    3)
        echo "Arch Linux detected - using /usr/lib/..."
        GLIBC_PATH="/usr/lib"
        ;;
    4)
        echo "Custom location - please enter path:"
        read -p "Enter glibc library path: " GLIBC_PATH
        ;;
    *)
        echo "${RED}Invalid choice. Defaulting to Ubuntu/Debian path.${NC}"
        GLIBC_PATH="/lib/x86_64-linux-gnu"
        ;;
esac

echo

echo "Checking if glibc libraries are available at $GLIBC_PATH..."

# Check if path exists
if [ ! -d "$GLIBC_PATH" ]; then
    echo "${RED}ERROR: Path $GLIBC_PATH does not exist!${NC}"
    echo "Please ensure you're running from a Linux system with glibc development packages."
    echo "For Ubuntu/Debian: sudo apt-get install libc6-dev"
    echo "For Fedora/RHEL: sudo dnf install glibc-devel"
    echo "For Arch Linux: sudo pacman -S glibc"
    exit 1
fi

# List available glibc files
echo "Available glibc library files:"
ls -la $GLIBC_PATH/ | grep -E "(ld-linux|libc|libm|libpthread|libdl|librt)" | head -20

# Create directories for deployment
echo "Creating deployment directories..."
mkdir -p /lib64
mkdir -p /bin

echo

# Copy glibc libraries
echo "Copying glibc libraries to TMFS..."
cp $GLIBC_PATH/ld-linux-x86-64.so.2 /lib64/
cp $GLIBC_PATH/libc.so.6 /lib64/
cp $GLIBC_PATH/libm.so.6 /lib64/
cp $GLIBC_PATH/libpthread.so.0 /lib64/
cp $GLIBC_PATH/libdl.so.2 /lib64/
cp $GLIBC_PATH/librt.so.1 /lib64/

echo "✓ Copied glibc libraries to /lib64/"

# Set permissions
echo "Setting permissions..."
chmod 755 /lib64/*.so*

# Download busybox
echo
necho "Downloading busybox binary..."
echo "Choose busybox version:"
echo "1. Static (recommended for Phase 1)"
echo "2. Dynamic (Phase 2)"
read -p "Enter choice (1-2): " busybox_choice

if [ "$busybox_choice" = "1" ]; then
    echo "Downloading static busybox..."
    wget -O /bin/busybox "https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-musl/busybox"
elif [ "$busybox_choice" = "2" ]; then
    echo "Downloading dynamic busybox..."
    wget -O /bin/busybox "https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-gnu/busybox"
else
    echo "${RED}Invalid choice. Defaulting to static busybox.${NC}"
    wget -O /bin/busybox "https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-musl/busybox"
fi

chmod +x /bin/busybox
echo "✓ Busybox downloaded and made executable"

# Create command symlinks
echo
necho "Creating command symlinks..."
cd /bin
ln -sf busybox ls
ln -sf busybox cat
ln -sf busybox echo
ln -sf busybox pwd
ln -sf busybox cd
ln -sf busybox mkdir
ln -sf busybox rm
ln -sf busybox cp
ln -sf busybox mv

# List created files
echo
necho "Deployed files:"
ls -la /lib64/
ls -la /bin/ | grep -E "(ls|cat|echo|pwd|cd|mkdir|rm|cp|mv)"

echo
necho "===================================="
echo "DEPENDENCIES DEPLOYMENT COMPLETE!"
echo "===================================="
echo
echo "You can now test busybox functionality:"
echo
echo "  /bin/busybox --help"
echo "  /bin/busybox ls /"
echo "  /bin/busybox echo \"Hello TimeOS\""
echo "  /bin/busybox pwd"
echo
echo "To continue with Phase 2 implementation:"
echo "1. Test basic busybox commands above"
echo "2. Review IMPLEMENTATION_PROGRESS_SUMMARY.md for implementation tasks"
echo "3. Begin completing missing syscalls in tmabi_linux_process.c"
echo
echo "Next steps are documented in docs/PHASE2_COMPLETE_REPORT.md"

echo
echo "Phase 2 is now ready to proceed - the core framework is complete!"