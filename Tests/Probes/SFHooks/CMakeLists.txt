# SFHooks probe (68k): Standard File's dialogs with hooks and filters.
add_application(SFHooks
	probe.c
	probe.r
	CREATOR "CLsf"
	)
set_target_properties(SFHooks PROPERTIES
	COMPILE_OPTIONS "-Wall;-Wno-array-bounds;-Wno-multichar;-ffunction-sections"
	LINK_FLAGS "-Wl,-gc-sections")
