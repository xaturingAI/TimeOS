
list(APPEND SOURCE
    main.c)

add_executable(tmfiles ${SOURCE})
set_module_type(tmfiles win32gui UNICODE)
add_importlibs(tmfiles user32 gdi32 comctl32 msvcrt kernel32)
add_cd_file(TARGET tmfiles DESTINATION reactos FOR all)
