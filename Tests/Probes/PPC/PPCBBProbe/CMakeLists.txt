# PPCBBProbe: the BBProbe oracle probe built for PowerPC (CFM), from the same
# source as the 68k BBProbe.
add_application(PPCBBProbe
	../../BBProbe/probe.c
	../../BBProbe/probe.r
	CREATOR "CLbp"
	)
set_target_properties(PPCBBProbe PROPERTIES
	COMPILE_OPTIONS "-Wall;-Wno-multichar")
