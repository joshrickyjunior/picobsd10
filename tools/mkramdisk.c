/* Create ramdisk.tar with the kernel ELF and the userspace ELF.
 *
 * Usage: mkramdisk <out.tar> NAME=PATH [NAME=PATH ...]
 *
 * The file starts with a real tar (ustar) archive, so standard tools can
 * list it:  tar -tvf build/ramdisk.tar
 *
 * After the tar data there is a table that the bootloader and the kernel use
 * to find the ELF files without a tar parser:
 *   - RAMDISK_ENTRY records: magic, name, offset, size
 *     (offset is from the start of the file)
 *   - a final 8 byte count of the records
 *   - the 9 byte marker "PATCHWORK"
 * Both sides read the table from the end backwards.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAGIC 0x7261646172ULL /* "radar" in little endian, see include/bootinfo.h */

typedef struct __attribute__((packed)) {
    uint64_t Magic;
    char Name[56];
    uint64_t Offset;
    uint64_t Size;
} RAMDISK_ENTRY;

static void put_le64(uint8_t *out, uint64_t value) {
    for (int i = 0; i < 8; i++) out[i] = (uint8_t)(value >> (i * 8));
}

static void put_octal(uint8_t *out, uint64_t value, int digits) {
    for (int i = digits - 1; i >= 0; i--) {
        out[i] = (uint8_t)('0' + (value & 7));
        value >>= 3;
    }
}

static void tar_header(uint8_t header[512], const char *name, uint64_t size) {
    memset(header, 0, 512);
    strncpy((char *)header, name, 100);
    memcpy(header + 100, "0000644", 8);
    memcpy(header + 108, "0000000", 8);
    memcpy(header + 116, "0000000", 8);
    put_octal(header + 124, size, 11);
    header[135] = 0;
    memcpy(header + 136, "00000000000", 12);
    memset(header + 148, ' ', 8);
    header[156] = '0';
    memcpy(header + 257, "ustar", 6);
    memcpy(header + 263, "00", 2);
    uint64_t checksum = 0;
    for (int i = 0; i < 512; i++) checksum += header[i];
    put_octal(header + 148, checksum, 6);
    header[154] = 0;
    header[155] = ' ';
}

static long padded_size(long size) {
    return (size + 511) & ~511L;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <out.tar> NAME=PATH [NAME=PATH ...]\n", argv[0]);
        return 1;
    }
    const char *out_path = argv[1];
    int count = argc - 2;

    RAMDISK_ENTRY *entries = calloc((size_t)count, sizeof(RAMDISK_ENTRY));
    uint8_t **data = calloc((size_t)count, sizeof(uint8_t *));
    long *sizes = calloc((size_t)count, sizeof(long));
    if (!entries || !data || !sizes) {
        fprintf(stderr, "mkramdisk: out of memory\n");
        return 1;
    }

    long tar_size = 0;
    for (int i = 0; i < count; i++) {
        char *arg = argv[i + 2];
        char *eq = strchr(arg, '=');
        if (!eq) {
            fprintf(stderr, "mkramdisk: bad argument: %s\n", arg);
            return 1;
        }
        size_t name_len = (size_t)(eq - arg);
        if (name_len > 55) {
            fprintf(stderr, "mkramdisk: name too long: %.*s\n", (int)name_len, arg);
            return 1;
        }
        char name[56];
        memcpy(name, arg, name_len);
        name[name_len] = 0;
        const char *path = eq + 1;

        FILE *in = fopen(path, "rb");
        if (!in) {
            fprintf(stderr, "mkramdisk: cannot open %s\n", path);
            return 1;
        }
        fseek(in, 0, SEEK_END);
        long size = ftell(in);
        fseek(in, 0, SEEK_SET);
        if (size < 0) {
            fprintf(stderr, "mkramdisk: cannot read %s\n", path);
            return 1;
        }
        data[i] = malloc(size > 0 ? (size_t)size : 1);
        if (!data[i]) {
            fprintf(stderr, "mkramdisk: out of memory\n");
            return 1;
        }
        if (size > 0 && fread(data[i], 1, (size_t)size, in) != (size_t)size) {
            fprintf(stderr, "mkramdisk: cannot read %s\n", path);
            return 1;
        }
        fclose(in);
        sizes[i] = size;

        /* Data starts 512 bytes after the tar header. */
        entries[i].Magic = MAGIC;
        memset(entries[i].Name, 0, sizeof(entries[i].Name));
        memcpy(entries[i].Name, name, name_len);
        entries[i].Offset = (uint64_t)(tar_size + 512);
        entries[i].Size = (uint64_t)size;
        tar_size += 512 + padded_size(size);
    }

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        fprintf(stderr, "mkramdisk: cannot write %s\n", out_path);
        return 1;
    }

    long offset = 0;
    for (int i = 0; i < count; i++) {
        uint8_t header[512];
        tar_header(header, entries[i].Name, (uint64_t)sizes[i]);
        fwrite(header, 1, 512, out);
        if (sizes[i] > 0) fwrite(data[i], 1, (size_t)sizes[i], out);
        long pad = padded_size(sizes[i]) - sizes[i];
        for (long p = 0; p < pad; p++) fputc(0, out);
        offset += 512 + padded_size(sizes[i]);
    }
    for (int i = 0; i < 1024; i++) fputc(0, out);
    /* Tar trailer is 1024 bytes: include it in the tar size. */
    tar_size += 1024;

    for (int i = 0; i < count; i++) {
        uint8_t raw[80];
        put_le64(raw, entries[i].Magic);
        memcpy(raw + 8, entries[i].Name, 56);
        put_le64(raw + 64, entries[i].Offset);
        put_le64(raw + 72, entries[i].Size);
        fwrite(raw, 1, 80, out);
    }
    uint8_t count_bytes[8];
    put_le64(count_bytes, (uint64_t)count);
    fwrite(count_bytes, 1, 8, out);
    fwrite("PATCHWORK", 1, 9, out); /* marker after the table, checked by the kernel */

    if (ferror(out) || fclose(out) != 0) {
        fprintf(stderr, "mkramdisk: write error on %s\n", out_path);
        return 1;
    }

    printf("ramdisk.tar: %ld bytes tar + %ld bytes table\n", tar_size,
           (long)count * (long)sizeof(RAMDISK_ENTRY) + 8);
    for (int i = 0; i < count; i++) {
        printf("  %s: offset=0x%llx size=0x%llx\n", entries[i].Name,
               (unsigned long long)entries[i].Offset,
               (unsigned long long)entries[i].Size);
    }

    for (int i = 0; i < count; i++) free(data[i]);
    free(data);
    free(sizes);
    free(entries);
    return 0;
}
