# PPCSFHooks: the SFHooks probe built for PowerPC (its UPPs routine
# descriptors for PowerPC code).
add_application(PPCSFHooks
	../../SFHooks/probe.c
	../../SFHooks/probe.r
	CREATOR "CLsp"
	)
set_target_properties(PPCSFHooks PROPERTIES
	COMPILE_OPTIONS "-Wall;-Wno-multichar")
