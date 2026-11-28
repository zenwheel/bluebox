/* QuickTime 5's wired lists (qt_wired_list.c). */
#ifndef QT_WIRED_LIST_H
#define QT_WIRED_LIST_H

#include <stdbool.h>

typedef struct qlnode qlnode;

/* The list of a movie (track -1) or one of its tracks, made if asked. */
qlnode *ql_list(const void *owner, int track, bool make);
/* A movie's lists gone (NULL: every list). */
void ql_forget(const void *owner);
/* The element a path names ("" the root), NULL if none. */
qlnode *ql_find(qlnode *root, const char *path);
int ql_count(const qlnode *q);
const char *ql_value(const qlnode *q);
/* The path of a child of parent by index (1 on), malloc'd ("" if none). */
char *ql_path_by_index(qlnode *root, const char *parent, int index);
/* A new element named so under parent before index (past the end: last). */
bool ql_add(qlnode *root, const char *parent, int index, const char *name);
/* parent's children from..to (to past the end: the rest). */
bool ql_remove(qlnode *root, const char *parent, int from, int to);
bool ql_set(qlnode *root, const char *path, const char *value);
/* XML's elements under parent before index; its values over the like
 * named elements under parent; an element (the root: its children) as XML,
 * malloc'd. */
bool ql_paste_xml(qlnode *root, const char *xml, const char *parent, int index);
bool ql_match_xml(qlnode *root, const char *xml, const char *parent);
char *ql_xml(qlnode *root, const char *path);

#endif
