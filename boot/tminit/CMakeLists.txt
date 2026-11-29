
# TimeOS init: Dinit, built as a static Linux x86-64 program and staged in
# the boot image. See docs/design/dinit-init.md.
#
# The kernel (ntoskrnl/tmabi/tmabi_init.c) loads it from
#   \SystemRoot\TimeOS\linux\sbin\dinit
# copies everything staged in linux\sbin and linux\bin to /usr/sbin and
# /usr/bin of the in-memory root, and seeds /etc/dinit.d from dinit.d/ plus
# mode-dinit/ or mode-companion/ in this folder (by TM_INIT_MODE). The
# service files are compiled into the kernel by ntoskrnl/ntos.cmake.
#
# tm-ntsession (tm-ntsession.c) is the TimeOS helper Dinit runs as its
# nt-session service when TM_INIT_MODE=DINIT.

set(_tm_dinit_source "${REACTOS_SOURCE_DIR}/submodules/dinit")
set(_tm_dinit_mconfig "${CMAKE_CURRENT_SOURCE_DIR}/mconfig.TimeOS")
set(_tm_dinit_out "${CMAKE_CURRENT_BINARY_DIR}/out")
set(_tm_dinit_programs dinit dinitctl dinit-check dinit-monitor shutdown tm-ntsession)

if(NOT TM_DINIT_PREBUILT_DIR AND NOT EXISTS "${_tm_dinit_source}/src/dinit.cc")
    message(FATAL_ERROR
        "ENABLE_TM_DINIT is on but the Dinit sources are not checked out in ${_tm_dinit_source}. "
        "Run: scripts/feeds update dinit   (or turn ENABLE_TM_DINIT off)")
endif()

set(_tm_dinit_outputs)
foreach(_prog ${_tm_dinit_programs})
    list(APPEND _tm_dinit_outputs "${_tm_dinit_out}/${_prog}")
endforeach()

if(TM_DINIT_PREBUILT_DIR)
    # Prebuilt binaries: the only way on a non-Linux build host.
    set(_tm_dinit_inputs)
    foreach(_prog ${_tm_dinit_programs})
        if(NOT EXISTS "${TM_DINIT_PREBUILT_DIR}/${_prog}")
            message(FATAL_ERROR "TM_DINIT_PREBUILT_DIR has no '${_prog}' (${TM_DINIT_PREBUILT_DIR})")
        endif()
        list(APPEND _tm_dinit_inputs "${TM_DINIT_PREBUILT_DIR}/${_prog}")
    endforeach()
    add_custom_command(
        OUTPUT ${_tm_dinit_outputs}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_tm_dinit_out}"
        COMMAND ${CMAKE_COMMAND} -E copy ${_tm_dinit_inputs} "${_tm_dinit_out}"
        DEPENDS ${_tm_dinit_inputs}
        COMMENT "TimeOS: staging prebuilt Dinit from ${TM_DINIT_PREBUILT_DIR}"
        VERBATIM)
elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    file(GLOB_RECURSE _tm_dinit_sources CONFIGURE_DEPENDS
         "${_tm_dinit_source}/src/*.cc"
         "${_tm_dinit_source}/src/includes/*.h"
         "${_tm_dinit_source}/dasynq/include/*.h"
         "${_tm_dinit_source}/build/tools/*.cc")
    list(FILTER _tm_dinit_sources EXCLUDE REGEX "/(tests|igr-tests)/")
    add_custom_command(
        OUTPUT ${_tm_dinit_outputs}
        COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/build-dinit.sh"
                "${_tm_dinit_source}" "${_tm_dinit_mconfig}"
                "${CMAKE_CURRENT_BINARY_DIR}/work" "${_tm_dinit_out}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/build-dinit.sh"
                "${CMAKE_CURRENT_SOURCE_DIR}/tm-ntsession.c"
                "${_tm_dinit_mconfig}"
                "${_tm_dinit_source}/build/version.conf"
                ${_tm_dinit_sources}
        COMMENT "TimeOS: building Dinit for the Linux personality"
        VERBATIM)
else()
    message(FATAL_ERROR
        "ENABLE_TM_DINIT needs a Linux build host to compile Dinit. On this host "
        "(${CMAKE_HOST_SYSTEM_NAME}) set TM_DINIT_PREBUILT_DIR to a directory holding static "
        "Linux x86-64 builds of: ${_tm_dinit_programs}")
endif()

add_custom_target(tm_dinit ALL DEPENDS ${_tm_dinit_outputs})

# Staging location until the Layout E software store exists on disk
# (/Software/Dinit/<version>-linux-x64/Files/usr/...).
add_cd_file(TARGET tm_dinit FILE "${_tm_dinit_out}/dinit"
            DESTINATION reactos/TimeOS/linux/sbin FOR all)
add_cd_file(TARGET tm_dinit FILE "${_tm_dinit_out}/shutdown"
            DESTINATION reactos/TimeOS/linux/sbin FOR all)
add_cd_file(TARGET tm_dinit FILE "${_tm_dinit_out}/tm-ntsession"
            DESTINATION reactos/TimeOS/linux/sbin FOR all)
# Shell scripts (need busybox): NT services for Dinit, tmctl
add_cd_file(FILE "${CMAKE_CURRENT_SOURCE_DIR}/scripts/tm-nt-services"
            DESTINATION reactos/TimeOS/linux/sbin FOR all)
add_cd_file(FILE "${CMAKE_CURRENT_SOURCE_DIR}/scripts/tm-boot-text-off"
            DESTINATION reactos/TimeOS/linux/sbin FOR all)
add_cd_file(FILE "${CMAKE_CURRENT_SOURCE_DIR}/scripts/tmctl"
            DESTINATION reactos/TimeOS/linux/bin FOR all)
foreach(_prog dinitctl dinit-check dinit-monitor)
    add_cd_file(TARGET tm_dinit FILE "${_tm_dinit_out}/${_prog}"
                DESTINATION reactos/TimeOS/linux/bin FOR all)
endforeach()

# busybox, when the builder supplies one (TM_BUSYBOX_BINARY). The kernel
# copies linux\rootbin to /bin; the busybox-install service makes the applet
# links at every boot.
if(TM_BUSYBOX_BINARY)
    if(NOT EXISTS "${TM_BUSYBOX_BINARY}" OR IS_DIRECTORY "${TM_BUSYBOX_BINARY}")
        message(FATAL_ERROR "TM_BUSYBOX_BINARY is not a file: ${TM_BUSYBOX_BINARY}")
    endif()
    # ELF, 64-bit, little endian, machine x86-64 (e_machine 0x3e at offset 18)
    file(READ "${TM_BUSYBOX_BINARY}" _tm_busybox_head LIMIT 20 HEX)
    if(NOT _tm_busybox_head MATCHES "^7f454c460201[0-9a-f]+3e00$")
        message(FATAL_ERROR
            "TM_BUSYBOX_BINARY is not a Linux x86-64 ELF program: ${TM_BUSYBOX_BINARY}")
    endif()
    # A dynamically linked busybox names its loader in PT_INTERP. Only
    # musl's can be shipped (TM_MUSL_LOADER); without it /bin/busybox would
    # fail with ENOENT at boot and the root would have no shell.
    file(STRINGS "${TM_BUSYBOX_BINARY}" _tm_busybox_interp REGEX "^/lib6?4?/ld-" LIMIT_COUNT 1)
    if(_tm_busybox_interp)
        if(NOT _tm_busybox_interp MATCHES "^/lib/ld-musl-x86_64\\.so\\.1$")
            message(FATAL_ERROR
                "TM_BUSYBOX_BINARY needs the loader ${_tm_busybox_interp}; only musl's "
                "(/lib/ld-musl-x86_64.so.1, TM_MUSL_LOADER) can be put in the image")
        endif()
        if(NOT TM_MUSL_LOADER)
            message(FATAL_ERROR
                "TM_BUSYBOX_BINARY is linked dynamically against musl: set TM_MUSL_LOADER "
                "(LinuxBase/build-busybox-dynamic.sh gathers both)")
        endif()
    endif()
    add_cd_file(FILE "${TM_BUSYBOX_BINARY}" DESTINATION reactos/TimeOS/linux/rootbin
                NAME_ON_CD busybox FOR all)
    message(STATUS "TimeOS init: busybox from ${TM_BUSYBOX_BINARY}")

    # GPL-2.0: the source goes with the binary. Every source archive and build
    # configuration in the binary's folder is shipped next to it
    # (LinuxBase/fetch.sh busybox puts all three in one folder).
    get_filename_component(_tm_busybox_dir "${TM_BUSYBOX_BINARY}" DIRECTORY)
    file(GLOB _tm_busybox_sources
         "${_tm_busybox_dir}/*.tar.*" "${_tm_busybox_dir}/*.tgz" "${_tm_busybox_dir}/*.config")
    if(_tm_busybox_sources)
        foreach(_tm_busybox_source ${_tm_busybox_sources})
            add_cd_file(FILE "${_tm_busybox_source}" DESTINATION reactos/TimeOS/linux/src/busybox FOR all)
        endforeach()
    else()
        message(WARNING
            "TM_BUSYBOX_BINARY is set but no busybox source (*.tar.*) or build configuration "
            "(*.config) is in ${_tm_busybox_dir}. An image with busybox that is passed on must "
            "come with its source (GPL-2.0). Use LinuxBase/fetch.sh busybox.")
    endif()
endif()

# LinuxBase packages (TM_LINUXBASE_ARCHIVES): cpio "newc" archives the kernel
# unpacks into the Linux root at boot. The sources found next to each go
# with it (GPL).
foreach(_tm_archive ${TM_LINUXBASE_ARCHIVES})
    if(NOT EXISTS "${_tm_archive}" OR IS_DIRECTORY "${_tm_archive}")
        message(FATAL_ERROR "TM_LINUXBASE_ARCHIVES: not a file: ${_tm_archive}")
    endif()
    file(READ "${_tm_archive}" _tm_archive_head LIMIT 6 HEX)
    if(NOT _tm_archive_head STREQUAL "303730373031")
        message(FATAL_ERROR "TM_LINUXBASE_ARCHIVES: not a cpio newc archive: ${_tm_archive}")
    endif()
    get_filename_component(_tm_archive_name "${_tm_archive}" NAME_WE)
    get_filename_component(_tm_archive_dir "${_tm_archive}" DIRECTORY)
    add_cd_file(FILE "${_tm_archive}" DESTINATION reactos/TimeOS/linux/packages FOR all)
    file(GLOB _tm_archive_sources "${_tm_archive_dir}/*.tar.*" "${_tm_archive_dir}/*.tgz")
    if(EXISTS "${_tm_archive_dir}/SOURCES.txt")
        # A package of unchanged upstream binaries (LinuxBase alpine): its
        # SOURCES.txt says where the upstream sources are; they are not bundled.
        set(_tm_archive_sources "${_tm_archive_dir}/SOURCES.txt")
        message(WARNING
            "TM_LINUXBASE_ARCHIVES: ${_tm_archive_name} ships upstream binaries without their "
            "sources (see ${_tm_archive_dir}/SOURCES.txt). Fine for your own testing; an image "
            "that is passed on must carry the sources too.")
    endif()
    if(NOT _tm_archive_sources)
        message(FATAL_ERROR
            "TM_LINUXBASE_ARCHIVES: no source archive next to ${_tm_archive}; "
            "an image that is passed on must carry the source. Use LinuxBase/build.sh.")
    endif()
    foreach(_tm_source ${_tm_archive_sources})
        add_cd_file(FILE "${_tm_source}" DESTINATION reactos/TimeOS/linux/src/${_tm_archive_name} FOR all)
    endforeach()
    message(STATUS "TimeOS init: LinuxBase package ${_tm_archive_name} from ${_tm_archive}")
endforeach()

# musl's dynamic loader (TM_MUSL_LOADER). The kernel copies linux\rootlib to
# /lib, where every program linked against musl looks for it.
if(TM_MUSL_LOADER)
    if(NOT EXISTS "${TM_MUSL_LOADER}" OR IS_DIRECTORY "${TM_MUSL_LOADER}")
        message(FATAL_ERROR "TM_MUSL_LOADER is not a file: ${TM_MUSL_LOADER}")
    endif()
    # ELF, 64-bit, little endian, shared object (e_type 3), machine x86-64
    file(READ "${TM_MUSL_LOADER}" _tm_musl_head LIMIT 20 HEX)
    if(NOT _tm_musl_head MATCHES "^7f454c460201[0-9a-f]+03003e00$")
        message(FATAL_ERROR "TM_MUSL_LOADER is not an x86-64 ELF shared object: ${TM_MUSL_LOADER}")
    endif()
    file(STRINGS "${TM_MUSL_LOADER}" _tm_musl_mark REGEX "musl libc" LIMIT_COUNT 1)
    if(NOT _tm_musl_mark)
        message(WARNING "TM_MUSL_LOADER does not look like musl's libc.so: ${TM_MUSL_LOADER}")
    endif()
    add_cd_file(FILE "${TM_MUSL_LOADER}" DESTINATION reactos/TimeOS/linux/rootlib
                NAME_ON_CD ld-musl-x86_64.so.1 FOR all)
    message(STATUS "TimeOS init: musl loader from ${TM_MUSL_LOADER}")

    # MIT: the copyright notice goes with the copy
    get_filename_component(_tm_musl_dir "${TM_MUSL_LOADER}" DIRECTORY)
    set(_tm_musl_copyright "")
    foreach(_c "${_tm_musl_dir}/COPYRIGHT" "${_tm_musl_dir}/../COPYRIGHT"
               "/usr/share/licenses/musl/COPYRIGHT" "/usr/share/doc/musl/COPYRIGHT")
        if(NOT _tm_musl_copyright AND EXISTS "${_c}")
            set(_tm_musl_copyright "${_c}")
        endif()
    endforeach()
    if(_tm_musl_copyright)
        add_cd_file(FILE "${_tm_musl_copyright}" DESTINATION reactos/TimeOS/linux/src/musl FOR all)
    else()
        message(WARNING
            "No musl COPYRIGHT file next to TM_MUSL_LOADER or in /usr/share/licenses/musl. "
            "An image with musl that is passed on must carry musl's copyright notice (MIT).")
    endif()
endif()

# Keep a readable copy of the service descriptions next to the binaries.
# The same set ntoskrnl/ntos.cmake compiles into the kernel.
if(TM_INIT_MODE STREQUAL "DINIT")
    set(_tm_dinit_mode_dir "mode-dinit")
else()
    set(_tm_dinit_mode_dir "mode-companion")
endif()
file(GLOB _tm_dinit_services CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/dinit.d/*"
     "${CMAKE_CURRENT_SOURCE_DIR}/${_tm_dinit_mode_dir}/*")
if(TM_BUSYBOX_BINARY)
    # with-busybox/linux-base replaces dinit.d/linux-base
    list(FILTER _tm_dinit_services EXCLUDE REGEX "/dinit\\.d/linux-base$")
    file(GLOB _tm_busybox_services CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/with-busybox/*")
    list(APPEND _tm_dinit_services ${_tm_busybox_services})
endif()
foreach(_service ${_tm_dinit_services})
    add_cd_file(FILE "${_service}" DESTINATION reactos/TimeOS/linux/etc/dinit.d FOR all)
endforeach()

message(STATUS "TimeOS init: Dinit enabled, mode ${TM_INIT_MODE}")
