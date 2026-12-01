/*
 * The native SDK's tests, in C (Tests/ToolboxTests/NativeSDKTests.swift
 * calls them): the SDK's own header declares the classic names, which the
 * test target's Swift also sees from Carbon (another test imports it), so
 * the SDK is used from C, as a native program would, and only these come
 * across.  Each returns NULL when it passes, else what failed.
 */
#ifndef SDK_TESTS_H
#define SDK_TESTS_H

/* With a machine booted and a program launched (the SDK is attached and
 * detached by each). */
const char *sdk_test_records(void);
const char *sdk_test_textedit(void);
const char *sdk_test_modal_filter(void);
const char *sdk_test_control_action(void);
const char *sdk_test_resources(void);
const char *sdk_test_speech(const char *log);
/* The File Manager and Standard File, in folder dir (a host path). */
const char *sdk_test_files(const char *dir);
/* The Apple Event Manager's descriptors, lists, records and events. */
const char *sdk_test_apple_events(void);
/* Navigation Services' panels answered with host paths in folder dir. */
const char *sdk_test_navigation(const char *dir);
/* Open Transport against a web server of the test's own on 127.0.0.1. */
const char *sdk_test_open_transport(void);
/* The Printing Manager on a native THPrint, PrGeneral, the Carbon session
 * calls, the pages counted by a print handler of the test's own. */
const char *sdk_test_printing(void);
/* Navigation's event procedure and object filter (in folder dir). */
const char *sdk_test_navigation_procs(const char *dir);
/* MacsBug's break, stopping at a native program's next call. */
const char *sdk_test_debugger_break(void);
/* No machine needed. */
const char *sdk_test_memory(void);
/* BBRun from start to end: the script types, a screenshot is taken. */
const char *sdk_test_bbrun(const char *png);
/* BBRun without --headless, on a windowed host of the test's own: the
 * options handed over, main on a thread of its own reading the host's
 * input in the host's waits, the run ended as a quit. */
const char *sdk_test_bbrun_windowed(void);
/* A whole application run by BBRun: Apple event handlers given Open and
 * Print Documents (--open, --print), AESend to itself waiting for the
 * reply and Quit queued, the printed page a PDF (--print-to, through
 * pdf: the host's renderer), LaunchApplication's handler and command. */
const char *sdk_test_application(const char *dir, unsigned char (*pdf)(const void *job, const char *path));

/* M11's last slice (sdk_tests_m11.c). */
/* Open Transport's options in host order: OTOptionManagement, the
 * buffer's walk, the text forms. */
const char *sdk_test_ot_options(void);
/* The Sound Manager: commands with host records, callbacks, 'snd '
 * resources, double buffers, settings (a sound handler of the test's own
 * hears what plays). */
const char *sdk_test_sound(void);
/* The Scrap Manager's classic and Carbon calls, a promise kept natively. */
const char *sdk_test_scrap(void);
const char *sdk_test_vol_parms(void);
const char *sdk_test_custom_file(const char *dir);
const char *sdk_test_custom_definitions(void);
const char *sdk_test_ot_nocopy(void);
const char *sdk_test_sound_modifier(void);
/* PrDlgMain with a native init procedure extending PrJobInit's dialog,
 * its item procedure and filter. */
const char *sdk_test_print_hooks(void);
/* A native WDEF, CDEF, MDEF and LDEF, and a dialog's user item. */
const char *sdk_test_definitions(void);
/* ModalDialog with a filter and a sound channel with a callback, both
 * made by the Swift overlay from closures (attached by the caller); *heard is set by the
 * callback's closure (to the command's param1). */
const char *sdk_test_swift_closures(void *filter, void *sound_callback, int *heard, void *modifier, int *init_seen);

/* The Swift overlay's checks, written in Swift (Tests/SDKSwiftTestSupport):
 * its values and errors, and (with a machine launched) its closures. */
const char *sdk_swift_value_checks(void);
const char *sdk_swift_closure_checks(void);
/* Definition procedures by message, and the overlay's scoped calls,
 * handles, menu choices and events (a machine launched). */
const char *sdk_swift_definition_checks(void);

#endif
