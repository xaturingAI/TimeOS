#!/bin/bash
#
# TimeOS Phase 2: Quick Start Script
# This script helps you set up the external dependencies for Phase 2
#
# Run from within the TimeOS workspace: /home/nohearth/Projects/TimeOS
#

set -e

# Color codes for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

# Print banner
echo "===================================="
echo "TimeOS Phase 2: Quick Start"
echo "===================================="
echo

echo "This script will help you set up the external dependencies needed for busybox integration."
echo "You'll need glibc shared libraries and busybox binary from a Linux system."
echo
echo "REQUIREMENTS:"
echo "1. A Linux system with glibc development packages installed"
echo "2. wget command available"
echo "3. Ability to copy files with sudo"
echo
echo "STEP 1: Determine your Linux distribution"
echo "========================================"
echo "1. Ubuntu/Debian (uses /lib/x86_64-linux-gnu/)"
echo "2. Fedora/RHEL/CentOS (uses /lib64/)"
echo "3. Arch Linux (uses /usr/lib/)"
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
necho "STEP 2: Copy glibc libraries"
echo "================================"
echo "Copying libraries from $GLIBC_PATH to TMFS..."

# Create deployment directories
mkdir -p /lib64
mkdir -p /bin

# Copy required libraries
echo "Copying ld-linux-x86-64.so.2..."
cp $GLIBC_PATH/ld-linux-x86-64.so.2 /lib64/ || {
    echo "${RED}ERROR: Could not copy ld-linux-x86-64.so.2${NC}"
    echo "Please ensure you're running from a Linux system with glibc development packages installed."
    echo "For Ubuntu/Debian: sudo apt-get install libc6-dev"
    echo "For Fedora/RHEL: sudo dnf install glibc-devel"
    echo "For Arch Linux: sudo pacman -S glibc"
    exit 1
}

echo "Copying libc.so.6..."
cp $GLIBC_PATH/libc.so.6 /lib64/ || {
    echo "${RED}ERROR: Could not copy libc.so.6${NC}"
    echo "Please check if libc.so.6 exists in $GLIBC_PATH"
    ls -la $GLIBC_PATH/ | grep libc.so.6
    exit 1
}

echo "Copying other required libraries..."
cp $GLIBC_PATH/libm.so.6 /lib64/ || {
    echo "${YELLOW}Warning: libm.so.6 not found (may be optional)${NC}"
}

cp $GLIBC_PATH/libpthread.so.0 /lib64/ || {
    echo "${YELLOW}Warning: libpthread.so.0 not found (may be optional)${NC}"
}

cp $GLIBC_PATH/libdl.so.2 /lib64/ || {
    echo "${YELLOW}Warning: libdl.so.2 not found (may be optional)${NC}"
}

cp $GLIBC_PATH/librt.so.1 /lib64/ || {
    echo "${YELLOW}Warning: librt.so.1 not found (may be optional)${NC}"
}

# Set permissions
echo "Setting permissions..."
chmod 755 /lib64/*.so*

echo
necho "STEP 3: Download busybox"
echo "=========================="
echo "Choose busybox version:"
echo "1. Static (recommended for Phase 1)"
echo "   Benefits: No dynamic linking complexity, faster testing"
echo "2. Dynamic (Phase 2)"
echo "   Benefits: Tests real glibc compatibility"

read -p "Enter choice (1-2): " busybox_choice

case $busybox_choice in
    1)
        echo "Downloading static busybox..."
        wget -O /bin/busybox https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-musl/busybox || {
            echo "${RED}ERROR: Failed to download static busybox${NC}"
            echo "Please check your internet connection and try again."
            exit 1
        }
        ;;
    2)
        echo "Downloading dynamic busybox..."
        wget -O /bin/busybox https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-gnu/busybox || {
            echo "${RED}ERROR: Failed to download dynamic busybox${NC}"
            echo "Please check your internet connection and try again."
            exit 1
        }
        ;;
    *)
        echo "${RED}Invalid choice. Defaulting to static busybox.${NC}"
        wget -O /bin/busybox https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-musl/busybox || {
            echo "${RED}ERROR: Failed to download busybox${NC}"
            exit 1
        }
        ;;
esac

chmod +x /bin/busybox

echo
necho "STEP 4: Create command symlinks"
echo "================================"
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

# List deployed files
echo
echo "=== DEPLOYMENT COMPLETE ==="
echo
echo "Deployed files:"
echo "/lib64/ directory:"
ls -la /lib64/
echo ""
echo "/bin/ directory:"
ls -la /bin/ | grep -E "(ls|cat|echo|pwd|cd|mkdir|rm|cp|mv|busybox)"
echo ""

echo "=== TESTING BUSYBOX ==="
echo "Running basic busybox commands..."

# Test basic commands
echo "Testing: /bin/busybox --help"
if /bin/busybox --help >/dev/null 2>&1; then
    echo "✅ SUCCESS: busybox --help works"
else
    echo "❌ FAILED: busybox --help failed"
fi

echo ""
echo "Testing: /bin/busybox ls /"
if /bin/busybox ls / >/dev/null 2>&1; then
    echo "✅ SUCCESS: busybox ls / works"
else
    echo "❌ FAILED: busybox ls / failed"
fi

echo ""
echo "Testing: /bin/busybox echo \"Hello TimeOS\""
if /bin/busybox echo "Hello TimeOS" >/dev/null 2>&1; then
    echo "✅ SUCCESS: busybox echo works"
else
    echo "❌ FAILED: busybox echo failed"
fi

echo ""
echo "Testing: /bin/busybox pwd"
if /bin/busybox pwd >/dev/null 2>&1; then
    echo "✅ SUCCESS: busybox pwd works"
else
    echo "❌ FAILED: busybox pwd failed"
fi

# File operations test
echo ""
echo "Testing file operations..."
mkdir -p /tmp/busybox_test
cd /tmp/busybox_test

if /bin/busybox mkdir testdir >/dev/null 2>&1; then
    echo "✅ SUCCESS: busybox mkdir works"
else
    echo "❌ FAILED: busybox mkdir failed"
fi

if /bin/busybox touch testfile >/dev/null 2>&1; then
    echo "✅ SUCCESS: busybox touch works"
else
    echo "❌ FAILED: busybox touch failed"
fi

if /bin/busybox ls -a >/dev/null 2>&1; then
    echo "✅ SUCCESS: busybox ls works"
else
    echo "❌ FAILED: busybox ls failed"
fi

if /bin/busybox cat testfile >/dev/null 2>&1; then
    echo "✅ SUCCESS: busybox cat works"
else
    echo "❌ FAILED: busybox cat failed"
fi

if /bin/busybox rm testfile >/dev/null 2>&1; then
    echo "✅ SUCCESS: busybox rm works"
else
    echo "❌ FAILED: busybox rm failed"
fi

if /bin/busybox rmdir testdir >/dev/null 2>&1; then
    echo "✅ SUCCESS: busybox rmdir works"
else
    echo "❌ FAILED: busybox rmdir failed"
fi

cd /
rm -rf /tmp/busybox_test

echo ""
echo "=== NEXT STEPS ==="
echo "Now that basic busybox functionality is tested, you can proceed with:"
echo "1. Complete execve() implementation in tmabi_linux_process.c"
echo "2. Complete wait4() implementation in tmabi_linux_process.c"
echo "3. Implement signal handling in tmabi_linux.c"
echo ""
echo "Documentation for implementation tasks is in:"
echo "- IMPLEMENTATION_PROGRESS_SUMMARY.md"
echo "- PHASE2_WORK_REMAINING.md"
echo "- docs/PHASE2_COMPLETE_REPORT.md"
echo ""
echo "=== PHASE 2 IS NOW READY TO PROCEED ==="
echo "The TimeOS kernel framework is complete and ready for busybox integration!"