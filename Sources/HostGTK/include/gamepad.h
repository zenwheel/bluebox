/*
 * Game controllers on Linux (M12), for InputSprocket: what macOS's host
 * takes from GameController.framework (BlueBoxHost/GameControllers.swift),
 * taken here from the kernel's input devices (evdev, /dev/input/event*),
 * read as the kernel's gamepad interface lays a pad out
 * (Documentation/input/gamepad.rst: BTN_SOUTH, ABS_X and so on): up to
 * MACHINE_PADS of them, the first connected player 1's, each one's
 * buttons, sticks and triggers given to the machine (machine_set_gamepad)
 * whenever they change; pads plugged in later are found (inotify on
 * /dev/input), and one unplugged leaves its slot.
 *
 * evdev rather than SDL's game controller API: nothing to load or link,
 * the same devices SDL itself reads on Linux, readable by the person at
 * the desktop (udev's uaccess), and the kernel's drivers already give
 * Xbox, PlayStation, Switch and most USB pads the gamepad layout; SDL's
 * database would add only the rarer pads that report no gamepad buttons.
 *
 * Elsewhere than Linux it is empty.
 */
#ifndef HOSTGTK_GAMEPAD_H
#define HOSTGTK_GAMEPAD_H

#include <stdbool.h>
#include <stdint.h>

#include "machine.h"

/* Follow the host's game controllers from now on (a thread of its own;
 * once). */
void gtkhost_gamepads_start(void);

/* The mapping from a device's events to a pad's state, for the tests (no
 * devices wanted).  A device is described by what it reports: its USB
 * vendor, its key codes and its absolute axes with their ranges. */
typedef struct {
    uint16_t code;
    int32_t minimum, maximum, flat;
} gtkhost_pad_axis;

typedef struct gtkhost_pad gtkhost_pad;

/* A pad for a device, or NULL if the device is no game controller. */
gtkhost_pad *gtkhost_pad_new(uint16_t vendor, const char *name, const uint16_t *keys, int nkeys,
                             const gtkhost_pad_axis *axes, int naxes);
/* An input event (EV_KEY 1, EV_ABS 3; EV_SYN 0 ends a report): whether the
 * state changed with a report's end. */
bool gtkhost_pad_event(gtkhost_pad *pad, uint16_t type, uint16_t code, int32_t value);
void gtkhost_pad_state(const gtkhost_pad *pad, machine_gamepad *out);
void gtkhost_pad_free(gtkhost_pad *pad);

#endif
