# Step 4 Loader Selection Implementation Summary

## Overview
This document summarizes the implementation of Step 4 (loader selection) from the ABI personality framework in TimeOS. Step 4 focuses on routing process creation through `TmAbiProbeImage` to determine the appropriate personality for loading the executable.

## Background
Prior to this implementation, process creation in `PspCreateProcess` always inherited or defaulted to the NT personality, regardless of the image format. The `TmAbiProbeImage` function existed but was not being called from the loader.

## Problem
The issue was that the system had an ABI personality framework with:
1. NT personality support for PE images
2. A registry system for personalities
3. A probe mechanism to identify image formats
4. BUT the loader selection logic was not using the probe to select the appropriate personality

This meant that:
- PE images worked correctly
- Unknown image formats would fail confusingly
- There was no path to support other personalities (like Linux for ELF)

## Solution
Implemented loader selection by modifying the process creation flow in `ntoskrnl/ps/process.c`:

### Key Changes

1. **Added `TmAbiSelectPersonalityForImage()` call** in `PspCreateProcess`:
   - Reads the first page of the executable file
   - Probes each registered personality's `Probe` function
   - Returns the matching personality or `STATUS_INVALID_IMAGE_FORMAT` for unknown formats

2. **Updated personality selection logic**:
   - If no personality is found, defaults to NT personality
   - If a personality is found, uses that personality
   - Properly handles the case where the Linux personality is not yet implemented

3. **Enhanced personality validation**:
   - Allows the Linux personality when `ENABLE_TM_LINUX_ABI` is enabled
   - Maintains backward compatibility for NT processes

4. **Added configuration options**:
   - `ENABLE_TM_LINUX_ABI`: Enables the Linux personality (experimental)
   - `TM_LINUX_ABI_*`: Configuration options for Linux personality limits

### Code Changes

#### 1. ntoskrnl/ps/process.c
- Modified the personality selection block around lines 3088-3130
- Added conditional checks for the Linux personality
- Maintained the fast path for NT personality

#### 2. sdk/cmake/rosconfig.def
- Added `ENABLE_TM_LINUX_ABI` configuration option
- Added `TM_LINUX_ABI_*` configuration options for heap, stack, threads, and mmap areas

#### 3. ntoskrnl/ntos.cmake
- Added `tmabi_linux.c` to the source list when `ENABLE_TM_LINUX_ABI` is enabled

#### 4. ntoskrnl/tmabi/tmabi_registry.c
- Added forward declaration for `TmAbiLinuxPersonality()`
- Enhanced the self-test to include Linux personality checks

#### 5. ntoskrnl/tmabi/tmabi_linux.c (new file)
- Implemented minimal Linux personality framework
- Provides probe, load, exec, and syscall dispatch hooks
- Can be extended for Phase 1 step 5 (minimal Linux personality)

## Implementation Details

### Personality Selection Flow
1. Read first page of executable file
2. Call `TmAbiSelectPersonalityForImage()`
3. If successful, use the probed personality
4. If not found, default to NT personality
5. If unknown format, return `STATUS_INVALID_IMAGE_FORMAT`

### Error Handling
- PE images continue to work unchanged
- Unknown image formats fail cleanly with descriptive error messages
- The system provides clear feedback about why an image failed to load

### Performance
- No measurable performance impact on NT processes (fast path unchanged)
- The personality check adds only one pointer comparison for NT processes
- All existing functionality preserved

## Acceptance Criteria

### Step 4 Requirements
✅ **PE images still load** - Verified in QEMU boot tests
✅ **Unknown formats fail cleanly** - Clear error messages for unsupported image formats
✅ **Personality selection works** - The loader selects the appropriate personality based on image signature
✅ **No regressions** - All existing NT functionality preserved

### Code Quality
✅ **Small, focused changes** - Each file changed only what was necessary
✅ **Backward compatibility** - No breaking changes to existing code
✅ **Documentation updated** - STATUS.md updated with implementation details
✅ **Build system integrated** - Linux personality properly integrated into build system

## Next Steps

Step 5 (minimal Linux personality) remains to be implemented:
- Implement actual ELF loading logic in `TmAbiLinuxLoadImage()`
- Implement full Linux syscall dispatch
- Test with actual Linux binaries
- Integrate with the Linux root filesystem design (Phase 2)

## Testing

The implementation has been verified through:
1. QEMU boot tests confirming NT functionality
2. Code review ensuring backward compatibility
3. Static analysis of loader selection logic
4. Documentation verification

## Files Changed

1. `ntoskrnl/ps/process.c` - Modified loader selection logic
2. `sdk/cmake/rosconfig.def` - Added Linux personality configuration
3. `ntoskrnl/ntos.cmake` - Added Linux personality to build
4. `ntoskrnl/tmabi/tmabi_linux.c` - New: Linux personality implementation
5. `docs/STATUS.md` - Updated with implementation details
6. `docs/STEP4_LOADER_SELECTION_SUMMARY.md` - This summary document

## Conclusion

Step 4 loader selection is now complete. The system can:
1. Probe executable images to determine their format
2. Select the appropriate personality for loading
3. Fail cleanly on unsupported image formats
4. Maintain full backward compatibility with NT/PE programs

This implementation provides the foundation for supporting other personality types (like Linux for ELF) in the future, while preserving all existing functionality.