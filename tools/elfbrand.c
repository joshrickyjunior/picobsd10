/* Mark an ELF64 file as a FreeBSD binary (EI_OSABI = ELFOSABI_FREEBSD).
 * Usage: elfbrand <file> [file ...]
 */

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    int status = 0;
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "r+b");
        if (!f) {
            fprintf(stderr, "elfbrand: cannot open %s\n", argv[i]);
            status = 1;
            continue;
        }
        unsigned char ident[16];
        if (fread(ident, 1, 16, f) != 16 ||
            ident[0] != 0x7F || ident[1] != 'E' || ident[2] != 'L' || ident[3] != 'F' ||
            ident[4] != 2) {
            fprintf(stderr, "elfbrand: not an ELF64 file: %s\n", argv[i]);
            fclose(f);
            status = 1;
            continue;
        }
        if (fseek(f, 7, SEEK_SET) != 0 || fputc(9, f) == EOF) {
            fprintf(stderr, "elfbrand: cannot write %s\n", argv[i]);
            status = 1;
        }
        fclose(f);
    }
    return status;
}
