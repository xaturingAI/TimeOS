#!/bin/bash
# PHASE2_SETUP.sh - Setup for Phase 2 of TimeOS development
# This script prepares the build and provides initial setup instructions for Phase 2

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

# Color codes for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m' # No Color

# Function to print colored output
print_info() {
    echo -e "${BLUE}[INFO]${NC} $1"
}

print_success() {
    echo -e "${GREEN}[SUCCESS]${NC} $1"
}

print_warning() {
    echo -e "${YELLOW}[WARNING]${NC} $1"
}

print_error() {
    echo -e "${RED}[ERROR]${NC} $1"
}

# Function to check if a command exists
command_exists() {
    command -v "$1" >/dev/null 2>&1
}

# Check for required tools
print_info "Checking for required tools..."

if ! command_exists gcc; then
    print_error "GCC compiler is not installed. Please install GCC."
    exit 1
fi

if ! command_exists cmake; then
    print_error "CMake is not installed. Please install CMake."
    exit 1
fi

if ! command_exists ninja; then
    print_error "Ninja is not installed. Please install Ninja."
    exit 1
fi

if ! command_exists git; then
    print_error "Git is not installed. Please install Git."
    exit 1
fi

print_success "All required tools are installed."

# Create output directory for Phase 2
OUTPUT_DIR="${PROJECT_ROOT}/output-Clang-amd64-debug"
if [ ! -d "$OUTPUT_DIR" ]; then
    print_info "Creating output directory: $OUTPUT_DIR"
    mkdir -p "$OUTPUT_DIR"
fi

# Check if TMFS is built
if [ ! -f "${OUTPUT_DIR}/tmfs" ]; then
    print_warning "TMFS not found in output directory. It may not be built yet."
fi

# Function to display usage
usage() {
    cat << EOF
USAGE: $0 [OPTIONS]

Setup script for Phase 2 of TimeOS development.

OPTIONS:
    --help, -h              Show this help message
    --build-only           Only build the project, don't run tests
    --help-commands        Show available commands for Phase 2 development

DESCRIPTION:
    This script prepares the build environment and provides guidance for Phase 2.
    Phase 2 focuses on implementing a temporary Linux root with:
    - In-memory root with /bin, /usr, /etc, /dev, /proc, /tmp
    - Basic /dev nodes (null, zero, urandom, tty)
    - Minimal /proc filesystem
    - Implement syscalls needed by static busybox: sh, ls, cat, echo, cp, grep, sed

PHASE 2 REQUIREMENTS:
    1. Get glibc library files (libc.so.6, ld-linux-x86-64.so.2)
    2. Get busybox binary (static version)
    3. Deploy libraries to TMFS in /lib64, /usr/lib64
    4. Complete execve implementation (stack/auxv setup)
    5. Complete wait4 implementation (child process waiting)
    6. Implement signal handling syscalls

For more detailed documentation, see:
- docs/PHASE2_COMPLETE_REPORT.md
- docs/PHASE2_FINAL_STATUS.md
- docs/PHASE2_WORK_REMAINING.md

For detailed testing instructions:
- docs/PHASE2_TESTING_GUIDE.md
- TEST_LINUX_PERSONALITY.md
EOF
}

# Function to display available commands
show_commands() {
    cat << EOF
PHASE 2 DEVELOPMENT COMMANDS:

# Build and Configuration
./configure.sh menuconfig          # Open interactive configuration menu
./configure.sh -a amd64 menuconfig # Configure for AMD64 with interactive menu

# Build targets (from output-Clang-amd64-debug directory):
ninja bootcd                   # Build boot CD image
ninja liberntimg              # Build preinstalled disk image
ninja liberntvhd               # Build VHD disk image

# Test and Verification
test_hello.c                   # Simple NT test program
test_linux_elf.c              # Linux ELF test program

# Documentation:
docs/PHASE2_*.md                 # Phase 2 implementation reports

# Key files for development:
ntoskrnl/tmabi/                  # Linux ABI personality implementation
ntoskrnl/tmfs/                   # TimeOS Memory File System implementation

# Testing directories:
docs/TESTING/                    # Testing documentation
EOF
}

# Parse command line arguments
while [[ $# -gt 0 ]]; do
    case $1 in
        --help|-h)
            usage
            exit 0
            ;;
        --build-only)
            BUILD_ONLY=true
            shift
            ;;
        --help-commands)
            show_commands
            exit 0
            ;;
        *)
            print_error "Unknown option: $1"
            usage
            exit 1
            ;;
    esac
done

# Display welcome message
cat << EOF
==================================================
   TimeOS Phase 2 Development Setup
==================================================

This script prepares the development environment for Phase 2 of TimeOS.
Phase 2 focuses on implementing a temporary Linux root with in-memory filesystem
(TMFS) that supports the syscalls needed by static busybox.

Requirements:
- glibc library files (libc.so.6, ld-linux-x86-64.so.2, etc.)
- static busybox binary
- TMFS implementation

For more information:
- README.md (main project documentation)
- docs/PHASE2_COMPLETE_REPORT.md (Phase 2 implementation status)
- TEST_LINUX_PERSONALITY.md (Phase 2 testing guide)
EOF

# Build the project
print_info "Building TimeOS with TMFS and Linux ABI...

Building with flags:
  ENABLE_ABI_PERSONALITY=ON
  ENABLE_TM_LINUX_ABI=ON
  ARCH=amd64
  TOOLCHAIN=clang
  BUILD_TYPE=Debug
"

cd "$PROJECT_ROOT"

# Configure the build
print_info "Configuring build with menuconfig..."
./configure.sh -a amd64 menuconfig << EOF
ENABLE_ABI_PERSONALITY=ON
ENABLE_TM_LINUX_ABI=ON
ENABLE_TMFS=ON
EOF

# Build the project
print_info "Building TimeOS..."
cd "$OUTPUT_DIR"
ninja bootcd

if [ -f "bootcd.iso" ]; then
    print_success "Build completed successfully!"
    print_info "The boot CD image is available at: ${OUTPUT_DIR}/bootcd.iso"
    print_info "You can now test Phase 2 functionality in QEMU."
else
    print_error "Build failed. The bootcd.iso file was not created."
    exit 1
fi

print_info "Phase 2 setup completed!"
print_info "Next steps:"
print_info "1. Test the Linux personality with static busybox"
print_info "2. Implement missing syscalls (fork, clone, execve, wait4)"
print_info "3. Test with glibc library files (once obtained)"
print_info "4. Deploy libraries to TMFS"

exit 0