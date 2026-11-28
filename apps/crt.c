// Entry shim: the loader calls the ELF entry as entry(argc, argv); we pass the OS table in argv.
#include "bevel.h"

// A 4-byte-aligned object in every app's .rodata. elf_loader 2.1.0 rounds the size of .text up
// to a multiple of 4 when it maps sections; a .rodata with 1-byte alignment can then start inside
// that rounding, and its pointers get relocated as if they were code (strings read back as zeros
// or fault). Reading this constant keeps it, and so the alignment, in the image.
static const volatile int s_magic = 0x42564C31;

int bevel_entry(int magic, char **argv)
{
    if (magic != s_magic) return -1;
    return app_main((const bevel_api_t *)argv[0], argv[1]);
}
