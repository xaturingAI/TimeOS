
add_executable(tmterm tmterm.c)
set_module_type(tmterm win32cui UNICODE)
add_importlibs(tmterm msvcrt kernel32)
add_cd_file(TARGET tmterm DESTINATION reactos/system32 FOR all)
