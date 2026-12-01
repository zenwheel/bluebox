/*
 * The native SDK's tests for M11's leftovers (sdk_tests_rest.c), with a
 * machine booted and a program launched; each returns NULL when it
 * passes, else what failed.
 */
#ifndef SDK_TESTS_REST_H
#define SDK_TESTS_REST_H

/* OTAlloc's host records in Open Transport's calls, OTRcvUDErr, the time
 * stamps. */
const char *sdk_test_ot_alloc(void);
/* A print job's idle procedure after each page; InvokePDlgInitUPP and
 * InvokePrIdleUPP; the driver calls. */
const char *sdk_test_print_idle(void);
/* InvokeScrapPromiseKeeperUPP. */
const char *sdk_test_scrap_invoke(void);
/* The Sound Manager's Invoke calls, compression information, MACE, a
 * 'snd ' parsed, the Sound Converter (with a native fill procedure) and
 * sound preferences. */
const char *sdk_test_sound_formats(void);
/* The Sound Input Manager headless (silence): devices, settings, a
 * recording into the program's buffer with a native interrupt routine,
 * an asynchronous one with a completion, one into an AIFF file in folder
 * dir, and SndRecord's dialog. */
const char *sdk_test_recording(const char *dir);

#endif
