
add_executable(tm-ntsvc tm-ntsvc.c)
set_module_type(tm-ntsvc win32cui)
add_importlibs(tm-ntsvc advapi32 msvcrt kernel32)
add_cd_file(TARGET tm-ntsvc DESTINATION reactos/system32 FOR all)
