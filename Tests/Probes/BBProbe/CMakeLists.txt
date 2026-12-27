# BBProbe (68k): the differential drawing/numeric/text oracle probe.
add_application(BBProbe
	probe.c
	probe.r
	CREATOR "CLbb"
	)
set_target_properties(BBProbe PROPERTIES
	COMPILE_OPTIONS "-Wall;-Wno-multichar;-ffunction-sections"
	LINK_FLAGS "-Wl,-gc-sections")
