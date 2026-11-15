# ----------------------------------------------------------------------------
# TMFS build helper (TimeOS in-memory Linux root)
#
# This builds the TMFS sources into object files and a static library, and
# can syntax-check every file. It does NOT replace the kernel's real build:
# the kernel image is still produced by the main build system (ntos.cmake).
# Use this for fast "does it compile" feedback on its own.
#
# Usage:
#   make                 build objects and build/libtmfs.a
#   make check           syntax-check every file, report all errors at the end
#   make list-check      warn if a tmfs*.c file exists that is not in SRCS
#   make clean
#   make help
#
# A configured kernel build tree is required for the generated SDK headers.
# The default is ../../output-Clang-amd64-debug; override it with:
#   make KERNEL_BUILD=/path/to/output-Clang-amd64-debug
# Other useful overrides:
#   KCC=clang                       kernel C compiler (default: clang)
#   KTARGET=x86_64-w64-mingw32      kernel target triple
#   BUILD=/tmp/tmfs_build           where objects go (default: ./build)
# ----------------------------------------------------------------------------

KCC       ?= clang
KTARGET   ?= x86_64-w64-mingw32
KERNEL_BUILD ?= ../../output-Clang-amd64-debug
AR        ?= ar
BUILD     ?= build
SRCROOT   := ../..

# Mirrors the kernel compile definitions (see ntoskrnl/ntos.cmake and
# toolchain-clang.cmake). The CRT/SAL ones are required for the SDK headers.
DEFINES := \
	-D_WIN64 -D__REACTOS__ -D_AMD64_ -D_M_AMD64 -D_M_X64 \
	-D__x86_64__ -U_X86_ -DUWIN32 -U_USE_PSEH3 \
	-D_NTOSKRNL_ -D_NTSYSTEM_ -DNTKRNLVISTA \
	-DNVS -DEX_LEGACY_PUSH_LOCKS -DENABLE_ABI_PERSONALITY \
	-DNTDDI_VERSION=0x0A000010 -DWINVER=0xA00 \
	-D_WIN32_WINNT=0xA00 -D_WIN32_WINDOWS=0xA00 -D_WIN32_IE=0x603 \
	-D_SETUPAPI_VER=0xA00 -DDLL_EXPORT_VERSION=0xA00 \
	-DMINGW_HAS_SECURE_API=1 -D_CRT_SUPPRESS_RESTRICT \
	-D_GCC_SAL_CHECK_RETURN -D_GLIBCXX_HAVE_BROKEN_VSWPRINTF \
	-D_NEW_DELETE_OPERATORS_ -D_SEH_ENABLE_TRACE -D_USE_NATIVE_SEH=1 \
	-DUSE_COMPILER_EXCEPTIONS -DVER_PRODUCTMAJORVERSION=10 \
	-DVER_PRODUCTMINORVERSION=0 -DVER_PRODUCTBUILD=26100 \
	-DVER_PRODUCTBUILD_QFE=1

# Include order mirrors ntoskrnl/ntos.cmake plus the generated SDK headers.
INCLUDES := \
	-I. \
	-I$(SRCROOT) \
	-I$(KERNEL_BUILD)/ntoskrnl \
	-I$(KERNEL_BUILD)/ntoskrnl/include \
	-I$(KERNEL_BUILD)/ntoskrnl/include/internal \
	-I../include -I../include/internal \
	-I$(SRCROOT)/sdk/include \
	-I$(SRCROOT)/sdk/include/crt \
	-I$(SRCROOT)/sdk/include/ddk \
	-I$(SRCROOT)/sdk/include/ndk \
	-I$(SRCROOT)/sdk/include/psdk \
	-I$(SRCROOT)/sdk/include/reactos \
	-I$(SRCROOT)/sdk/include/reactos/libs \
	-I$(SRCROOT)/sdk/include/reactos/drivers \
	-I$(SRCROOT)/sdk/include/vcruntime \
	-I$(SRCROOT)/sdk/include/winrt \
	-I$(SRCROOT)/sdk/lib/drivers/arblib \
	-I$(SRCROOT)/sdk/lib/cmlib \
	-I$(SRCROOT)/sdk/lib/pseh/include \
	-I$(KERNEL_BUILD)/sdk/include \
	-I$(KERNEL_BUILD)/sdk/include/psdk \
	-I$(KERNEL_BUILD)/sdk/include/ddk \
	-I$(KERNEL_BUILD)/sdk/include/dxsdk \
	-I$(KERNEL_BUILD)/sdk/include/reactos \
	-I$(KERNEL_BUILD)/sdk/include/reactos/mc \
	-I$(SRCROOT)/sdk/include/dxsdk

CFLAGS ?= --target=$(KTARGET) -std=gnu99 -O1 -g -w \
	-fms-extensions -Wno-microsoft-anon-tag \
	-fno-strict-aliasing -fno-common -mlong-double-64 -nostdlibinc \
	-Wno-implicit-function-declaration

# Source files (explicit list so builds are deterministic). tmfs.h is the shared
# header; there is no tmfs.c. Add new files here; 'make list-check' tells you
# if you forgot one.
SRCS := \
	tmfs_dentry.c \
	tmfs_dev.c \
	tmfs_device.c \
	tmfs_dir.c \
	tmfs_fd.c \
	tmfs_file.c \
	tmfs_init.c \
	tmfs_inode.c \
	tmfs_inode_ops.c \
	tmfs_path.c \
	tmfs_pipe.c \
	tmfs_proc.c \
	tmfs_pty.c

OBJS  := $(SRCS:%.c=$(BUILD)/%.o)
DEPS  := $(OBJS:.o=.d)
LIB   := $(BUILD)/libtmfs.a

.PHONY: all check list-check clean help require-headers

all: require-headers list-check $(LIB)

require-headers:
	@if [ ! -f "$(KERNEL_BUILD)/sdk/include/psdk/ntdef.h" ]; then \
	  echo "ERROR: generated kernel headers not found under $(KERNEL_BUILD)"; \
	  echo "       Configure the kernel first (./configure.sh -a amd64), or set KERNEL_BUILD=..."; \
	  exit 1; \
	fi
	@mkdir -p $(BUILD)

$(LIB): $(OBJS)
	@echo "  AR      $@"
	@$(AR) rcs $@ $(OBJS)

# -MMD -MP: header dependencies, so editing tmfs.h rebuilds what includes it.
$(BUILD)/%.o: %.c | require-headers
	@echo "  CC      $<"
	@$(KCC) $(CFLAGS) $(DEFINES) $(INCLUDES) -MMD -MP -c $< -o $@

# Syntax-check each file separately and keep going, so one error does not
# hide the others. Exits nonzero if any file failed.
check: require-headers list-check
	@fail=0; \
	for f in $(SRCS); do \
	  if $(KCC) $(CFLAGS) $(DEFINES) $(INCLUDES) -fsyntax-only $$f 2> $(BUILD).err; then \
	    echo "  OK      $$f"; \
	  else \
	    echo "  FAILED  $$f"; cat $(BUILD).err; fail=$$((fail+1)); \
	  fi; \
	done; rm -f $(BUILD).err; \
	if [ $$fail -ne 0 ]; then echo "$$fail file(s) failed"; exit 1; \
	else echo "all $(words $(SRCS)) files OK"; fi

# Warn about tmfs*.c files that are not in SRCS (and SRCS entries that vanished).
list-check:
	@found="$(sort $(wildcard tmfs*.c))"; listed="$(sort $(SRCS))"; \
	for f in $$found; do case " $$listed " in *" $$f "*) ;; \
	  *) echo "WARNING: $$f exists but is not in SRCS";; esac; done; \
	for f in $$listed; do [ -f $$f ] || echo "WARNING: $$f is in SRCS but missing"; done

clean:
	rm -rf $(BUILD) $(BUILD).err

help:
	@sed -n '2,22p' Makefile

-include $(DEPS)
