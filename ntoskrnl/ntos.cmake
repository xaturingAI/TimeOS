
include_directories(
    ${REACTOS_SOURCE_DIR}
    ${REACTOS_SOURCE_DIR}/sdk/lib/drivers/arblib
    ${REACTOS_SOURCE_DIR}/sdk/lib/cmlib
    include
    ${CMAKE_CURRENT_BINARY_DIR}/include
    ${CMAKE_CURRENT_BINARY_DIR}/include/internal
    ${REACTOS_SOURCE_DIR}/sdk/include/reactos/drivers)

add_definitions(
    -D_NTOSKRNL_
    -D_NTSYSTEM_
    -DEX_LEGACY_PUSH_LOCKS
    -DNTDDI_VERSION=${REACTOS_TARGET_NTDDI})
set_source_files_properties(${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/kdwatchdog.c PROPERTIES COMPILE_DEFINITIONS "KD_LOG_WATCHDOG_DEFAULT_SECONDS=${_KD_LOG_WATCHDOG_DEFAULT_SECONDS}")

# KiBugCheckDebugBreak relies on native SEH catching the deliberate breakpoint.
# Clang otherwise only models synchronous exceptions at selected instructions.
if((ARCH STREQUAL "amd64" OR ARCH STREQUAL "arm64") AND CMAKE_C_COMPILER_ID STREQUAL "Clang" AND NOT USE_DUMMY_PSEH)
    set_property(SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/bug.c PROPERTY SKIP_PRECOMPILE_HEADERS ON)
    set_property(SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/bug.c APPEND PROPERTY COMPILE_OPTIONS -Xclang -fasync-exceptions)
endif()

if(ARCH STREQUAL "arm64")
    set_property(SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/irql.c ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/spinlock.c PROPERTY SKIP_PRECOMPILE_HEADERS ON)
    set_property(SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/irql.c ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/spinlock.c APPEND PROPERTY COMPILE_DEFINITIONS _NTHALDLL_)
endif()

list(APPEND SOURCE
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmalloc.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmapi.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmboot.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmconfig.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmcontrl.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmdata.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmdelay.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmhook.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmhvlist.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cminit.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmkcbncb.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmlazy.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmmapvw.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmnotify.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmparse.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmquota.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmse.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmsecach.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmsysini.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmtrans.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmvalche.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmwraprs.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/ntapi.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/dbgk/dbgkobj.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/dbgk/dbgkutil.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/atom.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/callback.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/dbgctrl.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/efi.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/event.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/evtpair.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/exintrin.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/fmutex.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/handle.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/harderr.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/hdlsterm.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/init.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/interlocked.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/keyedevt.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/license.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/locale.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/lookas.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/mutant.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/partition.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/profile.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/pushlock.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/resource.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/reserve.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/rundown.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/sem.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/shutdown.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/spinlock.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/sysinfo.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/time.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/timer.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/uuid.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/wddm.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/win32k.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/wnf.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/work.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/xipdisp.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/zone.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/dbcsname.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/fastio.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/faulttol.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/bytelock.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/cancelwait.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/filter.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/filtrctx.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/fsfilter.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/fsrtlpc.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/largemcb.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/mcb.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/name.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/notify.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/oplock.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/pnp.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/stackovf.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/tunnel.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fsrtl/unc.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fstub/disksup.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fstub/fstubex.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fstub/halstub.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/fstub/translate.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/inbv/bootanim.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/inbv/inbv.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/inbv/inbvgop.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/inbv/inbvport.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/adapter.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/arcname.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/bootlog.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/controller.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/device.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/deviface.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/bootcb.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/driver.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/error.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/file.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/iocomp.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/waitcomp.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/ioevent.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/iofunc.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/iommu.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/ksr.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/iomdl.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/iomgr.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/iorsrce.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/iotimer.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/iowork.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/irp.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/irq.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/ramdisk.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/rawfs.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/remlock.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/symlink.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/util.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/iomgr/volume.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/rootarb.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/dif.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/devaction.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/devnode.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/plugplay.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/pnpdma.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/pnpinit.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/pnpirp.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/pnpmap.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/pnpmgr.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/pnpnotify.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/pnpreport.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/pnppar.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/pnpres.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/pnpresdb.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/pnproot.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/pnpmgr/pnputil.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/io/debug.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/kdapi.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/kdbreak.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/kddata.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/kddump.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/kdinit.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/kdlock.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/kdprint.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/kdtrap.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/apc.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/balmgr.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/bug.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/clock.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/config.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/devqueue.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/dpc.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/eventobj.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/except.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/freeze.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/gate.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/gmutex.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ipi.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/passint.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/krnlinit.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/mutex.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/procgrp.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/processor.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/procinfo.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/procobj.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/profobj.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/queue.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/semphobj.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/smpdbg.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/spinlock.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/thrdobj.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/thrdschd.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/time.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/timerobj.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/wait.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/kse/kse.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/va/varegion.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/heap/heapcore.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/heap/heapseg.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/heap/heaplfh.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/heap/heapvs.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/heap/heaplarge.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/heap/heapdebug.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/track/tagtable.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/ex/exinit.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/ex/exalloc.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/ex/exfree.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/ex/exquota.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/ex/exquery.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/devicemap.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/obcallback.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/obdir.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/obhandle.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/obinit.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/oblife.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/oblink.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/obns.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/obname.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/obref.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/obsdcach.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/obsecure.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ob/obwait.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/po/events.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/po/poshtdwn.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/po/povolume.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/po/pep.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/po/pofx.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/po/power.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/po/powerlimit.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/po/hiber.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/po/sleep.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/po/standby.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/po/thermal.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/po/ttm.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/apiset.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/apphelp.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/debug.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/energy.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/job.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/kill.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/process.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/property.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/psmgr.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/psnotify.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/query.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/quota.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/security.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/state.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/thread.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/tls.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/win32.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/avltree.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/cmresource.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/guid.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/libsupp.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/locale.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/misc.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/security.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/system.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/time.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/unicode.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/wddm.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/access.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/accesschk.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/acl.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/audit.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/client.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/objtype.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/priv.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/sd.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/sddl.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/semgr.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/sid.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/sqos.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/srm.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/subject.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/token.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/tokenadj.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/tokencls.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/se/tokenlif.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/tm/enlist.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/tm/rm.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/tm/tm.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/tm/tx.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/vf/driver.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/wmi/etwlog.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/wmi/guidobj.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/wmi/pcw.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/wmi/provider.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/wmi/smbios.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/wmi/wmi.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/wmi/wmidrv.c)

list(APPEND SOURCE
    ${REACTOS_SOURCE_DIR}/ntoskrnl/alpc/alpchelp.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/alpc/alpcinit.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/alpc/alpcport.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/alpc/alpcconn.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/alpc/alpcsend.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/alpc/alpcattr.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/alpc/alpccompl.c
    ${REACTOS_SOURCE_DIR}/ntoskrnl/alpc/alpclpc.c)

if(DBG)
    list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/se/debug.c)
    if(KDBG)
        list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/kdwatchdog.c)
    endif()
endif()

list(APPEND ASM_SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/zw.S)

if(ARCH STREQUAL "i386")
    list(APPEND ASM_SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/i386/fastinterlck_asm.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/i386/ioport.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/ctxswitch.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/trap.s
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/usercall_asm.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/zeropage.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/i386/prefetch.S)
    list(APPEND SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/config/i386/cmhardwr.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/i386/kdx86.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/abios.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/cpu.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/context.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/exp.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/freeze.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/irqobj.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/kiinit.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/ldt.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/mtrr.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/patpge.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/thrdini.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/traphdlr.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/usercall.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/i386/v86vdm.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/i386/psctx.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/i386/psldt.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/vdm/vdmmain.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/vdm/vdmexec.c)
elseif(ARCH STREQUAL "amd64")
    list(APPEND ASM_SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/boot.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/ctxswitch.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/trap.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/usercall_asm.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/zeropage.S)
    list(APPEND SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/config/i386/cmhardwr.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/kdcontrol.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/amd64/kdx64.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/context.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/cpu.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/except.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/freeze.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/interrupt.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/ipi.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/irql.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/kiinit.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/krnlinit.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/spinlock.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/thrdini.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/amd64/psctx.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/stubs.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/traphandler.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/usercall.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/amd64/xstate.c)
elseif(ARCH STREQUAL "arm")
    list(APPEND ASM_SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/arm/ioport.s
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm/boot.s
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm/ctxswtch.s
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm/stubs_asm.s
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm/trap.s)
    list(APPEND SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/config/arm/cmhardwr.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/arm/kdarm.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm/cpu.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm/exp.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm/interrupt.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm/kiinit.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm/thrdini.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm/trapc.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm/usercall.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/arm/psctx.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/arm/rtlexcpt.c)
elseif(ARCH STREQUAL "arm64")
    include_directories(${REACTOS_SOURCE_DIR}/ntoskrnl/arch/arm64/include)
    list(REMOVE_ITEM SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ipi.c)
    list(APPEND ASM_SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/chkstk.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/earlyvec.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/fpstate_asm.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/trapvec.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/trapret.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/ctxswitch.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/usercall_asm.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/bootstack.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/zeropage.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/arm64/ehandler_asm.S
        ${REACTOS_SOURCE_DIR}/sdk/lib/crt/string/arm64/strcpy.S
        ${REACTOS_SOURCE_DIR}/sdk/lib/crt/string/arm64/wcscmp.S)
    list(APPEND SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/config/arm64/cmhardwr.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/arm64/init.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/arm64/probe.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/arm64/ioport.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/kdcontrol.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/arm64/kdarm64.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/atomics.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/boot.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/context.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/cpu.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/cpuaudit.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/early_uart.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/hypervisor.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/exceptinit.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/exp.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/floatstubs.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/freeze.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/interrupt.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/ipi.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/irql.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/kiinit.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/rtlshim.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/smpdbg.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/spinlock.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/stubs.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/thrdini.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/topology.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/trapc.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/trapdump.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/arm64/usercall.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/arm64/psctx.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/arm64/ehandler.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/arm64/rtlexcpt.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/arm64/rtlstubs.c)
elseif(ARCH STREQUAL "riscv64")
    list(REMOVE_ITEM SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ipi.c)
    list(APPEND ASM_SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/ctxswitch.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/entry.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/float.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/stack.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/trap.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/usercall.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/usercopy.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/syscall.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/vector.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/riscv64/capture.S)
    list(APPEND SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/config/riscv64/cmhardwr.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/riscv64/kdsup.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/cache.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/console.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/context.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/cpu.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/features.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/freeze.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/interrupt.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/ipi.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/irql.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/kiinit.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/pcr.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/spinlock.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/stack.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/stubs.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/syscall.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/thrdini.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/topology.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/tlb.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/trap.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/usercall.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/usercopy.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/vector.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64/xstate.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/riscv64/psctx.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/riscv64/rtlexcpt.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/riscv64/slist.c)
elseif(ARCH STREQUAL "ppc")
    list(REMOVE_ITEM SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ipi.c)
    list(APPEND ASM_SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/ctxswitch.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/entry.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/stack.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/syscall.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/trap.S
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/usercall.S)
    list(APPEND SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/config/ppc/cmhardwr.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ex/ppc/ioaccess.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd64/ppc/kdsup.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/atomic64.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/cache.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/console.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/context.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/cpu.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/interrupt.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/irql.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/kiinit.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/mmu.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/mp.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/spinlock.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/stack.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/stubs.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/syscall.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/thrdini.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/trap.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/usercall.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ke/ppc/usercopy.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/ps/ppc/psctx.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/rtl/ppc/rtlexcpt.c)
endif()

if(NOT _WINKD_)
if(KDBG)
    add_definitions(-DKDBG)
endif()

    if(ARCH STREQUAL "i386")
        list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/i386/kdserial.c)
        if(KDBG)
            list(APPEND ASM_SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/i386/kdb_help.S)
            list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/i386/i386-dis.c)
        endif()
    elseif(ARCH STREQUAL "amd64")
        list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/i386/kdserial.c)
        if(KDBG)
            list(APPEND ASM_SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/amd64/kdb_help.S)
            list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/i386/i386-dis.c)
        endif()
    elseif(ARCH STREQUAL "arm")
        list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/arm/kdserial.c)
    elseif(ARCH STREQUAL "arm64")
        list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/arm64/kdserial.c)
        if(KDBG)
            list(APPEND ASM_SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/arm64/kdb_help.S)
            list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/arm64/arm64-dis.c)
        endif()
    elseif(ARCH STREQUAL "ppc")
        list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/ppc/kdserial.c)
    elseif(ARCH STREQUAL "riscv64")
        list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/riscv64/kdserial.c)
        if(KDBG)
            list(APPEND ASM_SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/riscv64/kdb_help.S)
            list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/riscv64/riscv64-dis.c)
        endif()
    endif()

    if(KDBG)
        list(APPEND SOURCE
            ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/kdbg.c
            ${REACTOS_SOURCE_DIR}/ntoskrnl/nvs/pool/debug/poolkdbg.c
            ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/kdb.c
            ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/kdb_cli.c
            ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/kdb_cmdhist.c
            ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/kdb_expr.c
            ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/kdb_print.c
            ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/kdb_symbols.c
            ${REACTOS_SOURCE_DIR}/ntoskrnl/kdbg/kdb_symz.c)
    endif()

    list(APPEND SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/kdinfo.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/kdio.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/kdmain.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/kdnetio.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/kdprompt.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/kdps2kbd.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/kdserial.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/kdterminal.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/kd/kdusbkbd.c)

else()
    add_definitions(-D_WINKD_)
endif()

if(ENABLE_ABI_PERSONALITY)
    list(APPEND SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_registry.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_nt.c)
    add_definitions(-DENABLE_ABI_PERSONALITY)
endif()

if(ENABLE_TMFS)
    list(APPEND SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_init.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_inode.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_dentry.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_file.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_dir.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_dev.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_disk.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_sysfs.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_device.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_path.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_mount.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_proc.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_fd.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_pipe.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_xattr.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_pty.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_inode_ops.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_store.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmfs/tmfs_host.c)
    add_definitions(-DENABLE_TMFS)
    if(ENABLE_TM_PERSIST)
        add_definitions(-DENABLE_TM_PERSIST)
    endif()
endif()

if(ENABLE_TM_LINUX_ABI)
    list(APPEND SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_process.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_fs.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_event.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_socket.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_inet.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_misc.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_mount.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_fork.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_exec.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_signal.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_thread.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_futex.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_mmap.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_lock.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_at.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_xattr.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_inotify.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmrandom.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmrandom_core.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_proc.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_procsys.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_seccomp.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_sysctl.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_klog.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_caps.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_pidfd.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_shm.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_sysvipc.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_netlink.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_creds.c
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_tty.c)
    add_definitions(-DENABLE_TM_LINUX_ABI)
    if(ENABLE_TM_LINUX_VDSO)
        list(APPEND SOURCE
            ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_vdso.c
            ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmvdso_core.c)
        add_definitions(-DENABLE_TM_LINUX_VDSO)
    endif()
    if(ENABLE_TM_LINUX_INPUT)
        list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_input.c)
        add_definitions(-DENABLE_TM_LINUX_INPUT)
    endif()
    if(ENABLE_TM_LINUX_DRM)
        list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_drm.c)
        add_definitions(-DENABLE_TM_LINUX_DRM)
    endif()
    if(ENABLE_TM_LINUX_PE_EXEC)
        list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_pexec.c)
        add_definitions(-DENABLE_TM_LINUX_PE_EXEC)
    endif()
    if(ENABLE_TM_LINUX_VT)
        list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_vt.c
                           ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_linux_vtcon.c)
        add_definitions(-DENABLE_TM_LINUX_VT)
    endif()
endif()

if(ENABLE_TM_DINIT)
    if(NOT TM_INIT_MODE MATCHES "^(NT|COMPANION|DINIT)$")
        message(FATAL_ERROR "TM_INIT_MODE must be NT, COMPANION or DINIT, not '${TM_INIT_MODE}'")
    endif()

    # Compile the Dinit service descriptions into the kernel: the root
    # filesystem is in memory, so /etc/dinit.d is seeded at boot. They are
    # boot/tminit/dinit.d (every mode) plus boot/tminit/mode-dinit or
    # mode-companion (the services that differ with who starts the NT session).
    if(TM_INIT_MODE STREQUAL "DINIT")
        set(_tm_mode_dir "mode-dinit")
    else()
        set(_tm_mode_dir "mode-companion")
    endif()
    # With busybox in the image (TM_BUSYBOX_BINARY), boot/tminit/with-busybox
    # is added last; a file there replaces one of the same name from the
    # other two folders.
    set(_tm_service_dirs "dinit.d" "${_tm_mode_dir}")
    if(TM_BUSYBOX_BINARY)
        list(APPEND _tm_service_dirs "with-busybox")
    endif()
    set(_tm_services)
    set(_tm_service_names)
    foreach(_tm_service_dir ${_tm_service_dirs})
        file(GLOB _tm_dir_services CONFIGURE_DEPENDS
             "${REACTOS_SOURCE_DIR}/boot/tminit/${_tm_service_dir}/*")
        foreach(_tm_service ${_tm_dir_services})
            get_filename_component(_tm_service_name "${_tm_service}" NAME)
            list(FIND _tm_service_names "${_tm_service_name}" _tm_service_index)
            if(_tm_service_index GREATER -1)
                list(REMOVE_AT _tm_service_names ${_tm_service_index})
                list(REMOVE_AT _tm_services ${_tm_service_index})
            endif()
            list(APPEND _tm_service_names "${_tm_service_name}")
            list(APPEND _tm_services "${_tm_service}")
        endforeach()
    endforeach()
    list(SORT _tm_services)
    set(_tm_services_h "/* Generated from boot/tminit (${_tm_service_dirs}) by ntoskrnl/ntos.cmake. Do not edit. */\n")
    string(APPEND _tm_services_h "static const TM_INIT_SERVICE_FILE TmInitServiceFiles[] =\n{\n")
    foreach(_tm_service ${_tm_services})
        get_filename_component(_tm_service_name "${_tm_service}" NAME)
        if(NOT _tm_service_name MATCHES "^[A-Za-z0-9_.@-]+$")
            message(FATAL_ERROR "Unsupported Dinit service file name: ${_tm_service_name}")
        endif()
        file(READ "${_tm_service}" _tm_service_text)
        string(REPLACE "\\" "\\\\" _tm_service_text "${_tm_service_text}")
        string(REPLACE "\"" "\\\"" _tm_service_text "${_tm_service_text}")
        string(REPLACE "\r" "" _tm_service_text "${_tm_service_text}")
        string(REPLACE "\n" "\\n\"\n        \"" _tm_service_text "${_tm_service_text}")
        string(APPEND _tm_services_h "    { \"${_tm_service_name}\",\n        \"${_tm_service_text}\" },\n")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_tm_service}")
    endforeach()
    string(APPEND _tm_services_h "};\n")
    # ntos.cmake is included once per kernel flavour; write only on change so
    # the kernel is not rebuilt by every configure run.
    set(_tm_services_file "${REACTOS_BINARY_DIR}/sdk/include/reactos/tm_dinit_services.h")
    set(_tm_services_old "")
    if(EXISTS "${_tm_services_file}")
        file(READ "${_tm_services_file}" _tm_services_old)
    endif()
    if(NOT _tm_services_old STREQUAL _tm_services_h)
        file(WRITE "${_tm_services_file}" "${_tm_services_h}")
    endif()

    list(APPEND SOURCE
        ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmabi_init.c)
    add_definitions(-DENABLE_TM_DINIT)
    if(TM_BUSYBOX_BINARY)
        add_definitions(-DENABLE_TM_BUSYBOX)
    endif()
    if(TM_MUSL_LOADER)
        add_definitions(-DENABLE_TM_MUSL_LOADER)
    endif()
    if(TM_LINUXBASE_ARCHIVES)
        list(APPEND SOURCE ${REACTOS_SOURCE_DIR}/ntoskrnl/tmabi/tmcpio_core.c)
        add_definitions(-DENABLE_TM_LINUXBASE_ARCHIVES)
    endif()
    if(TM_INIT_MODE STREQUAL "COMPANION")
        add_definitions(-DTM_INIT_MODE_COMPANION)
    elseif(TM_INIT_MODE STREQUAL "DINIT")
        add_definitions(-DTM_INIT_MODE_DINIT)
    endif()
endif()
