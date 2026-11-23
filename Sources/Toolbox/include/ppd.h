/* PostScript Printer Description files (ppd.c): what a LaserWriter 8
 * PPD says about its printer, parsed from the text (Adobe's PPD
 * specification 4.3; older 3.x files too). */
#ifndef PPD_H
#define PPD_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { PPD_NAME = 41, PPD_TEXT = 64, PPD_MAX_UI = 40, PPD_MAX_CHOICES = 64, PPD_MAX_PAPERS = 64,
       PPD_MAX_RES = 12, PPD_MAX_CONSTRAINTS = 256 };
enum { PPD_PICK_ONE, PPD_PICK_MANY, PPD_BOOLEAN };

typedef struct {
    char name[PPD_NAME]; /* the option keyword: "Letter", "True" */
    char text[PPD_TEXT]; /* its translation (MacRoman), or the name */
} ppd_choice;

typedef struct {
    char key[PPD_NAME];  /* the main keyword, without its '*': "PageSize" */
    char text[PPD_TEXT]; /* its translation (MacRoman) */
    int type;            /* PPD_PICK_ONE ... */
    bool installable;    /* in the InstallableOptions group: Configure's */
    bool query;          /* has a *?key query (Auto Setup asks the printer) */
    char def[PPD_NAME];  /* *Default<key> */
    double order;        /* *OrderDependency */
    char section[16];    /* ExitServer, Prolog, DocumentSetup, PageSetup, JCLSetup, AnySetup */
    int nchoices;
    ppd_choice choices[PPD_MAX_CHOICES];
} ppd_ui;

typedef struct {
    char name[PPD_NAME];
    char text[PPD_TEXT];
    double width, height;       /* *PaperDimension, points */
    double llx, lly, urx, ury;  /* *ImageableArea, points from the bottom left */
} ppd_paper;

typedef struct {
    char key1[PPD_NAME], opt1[PPD_NAME], key2[PPD_NAME], opt2[PPD_NAME];
} ppd_constraint;

typedef struct {
    char path[PATH_MAX];  /* the file; "" for the generic one */
    bool generic;
    char nickname[128], shortnick[64], model[128], manufacturer[64]; /* MacRoman */
    char product[128];    /* *Product, its parentheses taken off */
    char psversion[64];   /* the first *PSVersion's version, likewise */
    int psrevision;       /* and its revision */
    char pcfile[16];
    int level;            /* *LanguageLevel */
    bool color;           /* *ColorDevice */
    long freevm;          /* *FreeVM */
    int nfonts;           /* the *Font entries: fonts in the printer */
    int throughput;       /* pages a minute */
    int npapers;
    ppd_paper papers[PPD_MAX_PAPERS];
    char default_paper[PPD_NAME];
    int nres;
    int res[PPD_MAX_RES]; /* dpi */
    int default_res;
    int nui;
    ppd_ui ui[PPD_MAX_UI];
    int nconstraints;
    ppd_constraint constraints[PPD_MAX_CONSTRAINTS];
} ppd_file;

/* Parse a PPD from its text (any line endings); false when it isn't one. */
bool ppd_parse(const char *text, size_t len, ppd_file *out);
/* A PPD file on the host; false when it can't be read or isn't one. */
bool ppd_load(const char *path, ppd_file *out);
/* The generic PPD (LaserWriter 8's "Generic"), made in code. */
void ppd_generic(ppd_file *out);
/* Whether a file starts as a PPD does. */
bool ppd_is_ppd(const char *path);

const ppd_ui *ppd_find_ui(const ppd_file *p, const char *key);
const ppd_paper *ppd_find_paper(const ppd_file *p, const char *name);
int ppd_find_choice(const ppd_ui *u, const char *name);
/* Whether choosing key/opt is ruled out by one of the choices given
 * ("key=opt" lines: the installable options, the job's). */
bool ppd_constrained(const ppd_file *p, const char *key, const char *opt, const char *choices);
/* The value of "*key opt:" (its PostScript), malloc'd; NULL if none.
 * An empty opt finds a keyword without one ("*?Option1:"). */
char *ppd_value(const ppd_file *p, const char *key, const char *opt);

/* The PPDs in a folder (the Printer Descriptions folder): their paths,
 * up to max; the count. */
int ppd_list(const char *folder, char (*paths)[PATH_MAX], int max);
/* The PPD in a folder whose *Product is product (and *PSVersion version,
 * if one matches); false if none. */
bool ppd_match(const char *folder, const char *product, const char *version, char *path, size_t size);

#endif
