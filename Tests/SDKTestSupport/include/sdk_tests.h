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
/* No machine needed. */
const char *sdk_test_memory(void);
/* BBRun from start to end: the script types, a screenshot is taken. */
const char *sdk_test_bbrun(const char *png);
/* BBRun without --headless, on a windowed host of the test's own: the
 * options handed over, main on a thread of its own reading the host's
 * input in the host's waits, the run ended as a quit. */
const char *sdk_test_bbrun_windowed(void);

#endif
