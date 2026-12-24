# FPUCond probe (68k): FScc and FBcc (68881/68040 floating-point
# conditionals) driving a real program, for the 68k JIT (PLAN M22).
# -m68020 turns on the 68881 so the inline FPU assembly assembles; the
# opcodes run on the default 68040 Blue Box presents.
add_application(FPUCond
	probe.c
	CREATOR "CLfp"
	)
set_target_properties(FPUCond PROPERTIES
	COMPILE_OPTIONS "-Wall;-m68020;-ffunction-sections"
	LINK_FLAGS "-Wl,-gc-sections")
