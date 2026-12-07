/*
 * main_dc.c - the Dreamcast entry point: the game's main (src/main.c, built
 * as virus_main) with the options of the Dreamcast build:
 *   --enhanced         the enhanced mode (landscape 24 cells deep, shading,
 *                      ground textures, synthesized sound)
 *   --data DIR         where VIRUS.ART is: /pc (dcload serving the project
 *                      folder) if it is there, else /cd
 */
#include <kos.h>
#include <stdio.h>

int virus_main(int argc, char **argv);

static int has_art(const char *dir) {
    static const char *names[] = { "VIRUS.ART", "Virus.art", "virus.art" };
    char path[64];
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, names[i]);
        FILE *f = fopen(path, "rb");
        if (f) {
            fclose(f);
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    const char *dir = has_art("/pc") ? "/pc" : "/cd";
    printf("virus: data from %s\n", dir);
    static char *args[] = {
        "virus", "--enhanced", "--data", NULL,
    };
    args[3] = (char *)dir;
    return virus_main((int)(sizeof args / sizeof *args), args);
}
