/* SFHooks' own Open dialog: System 7's standard items (as DLOG -6042
 * has them), then a "Show all" checkbox of its own, item 10. */
#include "Dialogs.r"

resource 'DLOG' (400) {
	{0, 0, 200, 344}, dBoxProc, invisible, noGoAway, 0x0, 400, "", noAutoCenter
};

resource 'DITL' (400) {
	{
		{135, 252, 155, 332}, Button { enabled, "Open" },
		{104, 252, 124, 332}, Button { enabled, "Cancel" },
		{0, 0, 0, 0}, UserItem { disabled },
		{29, 248, 49, 344}, UserItem { disabled },
		{56, 252, 76, 332}, Button { enabled, "Eject" },
		{79, 252, 99, 332}, Button { enabled, "Desktop" },
		{29, 12, 159, 230}, UserItem { enabled },
		{6, 12, 25, 230}, UserItem { disabled },
		{91, 251, 92, 333}, UserItem { disabled },
		{168, 12, 184, 120}, CheckBox { enabled, "Show all" }
	}
};
