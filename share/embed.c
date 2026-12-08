/* embed: puts files into C: `embed OUT.c NAME FILE [NAME FILE]...` writes `const char NAME[] = { 0x.., 0x00 };`
 * for each file, so the program carries the web player (share/player.*) and writes the page without any file
 * of its own on disk. Run by the Makefile at build time. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static bool embed(FILE *out, const char *name, const char *path)
{
    FILE *in = fopen(path, "rb");
    if (!in) {
        fprintf(stderr, "embed: cannot read %s\n", path);
        return false;
    }
    fprintf(out, "const char %s[] = {", name);
    unsigned char buf[4096];
    size_t got, col = 0;
    bool ok = true;
    while ((got = fread(buf, 1, sizeof buf, in)) > 0) {
        for (size_t i = 0; i < got; i++) {
            if (buf[i] == 0) { /* the text is used as a C string: a NUL inside would cut it short */
                fprintf(stderr, "embed: %s has a NUL byte\n", path);
                ok = false;
                break;
            }
            fprintf(out, "%s0x%02x,", col++ % 16 ? " " : "\n    ", buf[i]);
        }
        if (!ok) break;
    }
    ok = ok && !ferror(in);
    fclose(in);
    fprintf(out, "\n    0x00\n};\n");
    return ok && !ferror(out); /* a full disk shows here: fclose may not say it again */
}

int main(int argc, char **argv)
{
    if (argc < 4 || argc % 2 != 0) {
        fprintf(stderr, "usage: embed OUT.c NAME FILE [NAME FILE]...\n");
        return 2;
    }
    FILE *out = fopen(argv[1], "w");
    if (!out) {
        fprintf(stderr, "embed: cannot write %s\n", argv[1]);
        return 1;
    }
    bool ok = fprintf(out, "/* made by share/embed.c: do not edit */\n#include \"shareweb.h\"\n") > 0;
    for (int i = 2; ok && i + 1 < argc; i += 2) ok = embed(out, argv[i], argv[i + 1]);
    ok = !ferror(out) && fclose(out) == 0 && ok;
    if (!ok) remove(argv[1]);
    return ok ? 0 : 1;
}
