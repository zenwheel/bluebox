/*
 * SOMobjects for Mac OS (som.c): what the Contextual Menu Manager's
 * plug-in host (cmplugins.c) asks of the runtime.
 */
#ifndef SOM_H
#define SOM_H

#include <stdbool.h>

#include "mem.h"

/* The AbstractCMPlugin methods, in their release order. */
enum { SOM_CM_INITIALIZE, SOM_CM_EXAMINE_CONTEXT, SOM_CM_HANDLE_SELECTION, SOM_CM_POST_MENU_CLEANUP };

/* An instance of the class of that name (the one registered last), its
 * library loaded if need be: 0 if there is none. */
gaddr som_new_object_named(const char *name);
/* Whether an object is an AbstractCMPlugin, and the routine (transition
 * vector) it has for one of AbstractCMPlugin's methods. */
bool som_is_a_cm_plugin(gaddr obj);
gaddr som_cm_plugin_routine(gaddr obj, int method);
/* somFree: destroyed and its memory freed. */
void som_free_object(gaddr obj);
/* somGetGlobalEnvironment's Environment. */
gaddr som_environment(void);
/* A new program's runtime (cfm.c, with its fragments). */
void som_reset(void);

/* The Contextual Menu Manager's plug-ins (cmplugins.c), for
 * ContextualMenuSelect (menu.c): each examines the selection and its
 * commands go at the menu's end (the number of items added); after the
 * pop-up, the menu put back, the chosen plug-in item carried out (true)
 * and the plug-ins told to clean up.  A new program's are loaded afresh;
 * a rescan loads those added to the folder since. */
int cm_plugins_add(gaddr menu, gaddr selection);
bool cm_plugins_done(gaddr menu, uint32_t result, gaddr selection);
int cm_plugins_count(void);
void cm_plugins_reset(void);
void cm_plugins_rescan(void);

#endif
