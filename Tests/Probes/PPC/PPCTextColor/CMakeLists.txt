# PPCTextColor: the PowerPC-only companion to BBProbe, covering the Text
# Encoding Converter and ColorSync CMM batches the shared 68k+PPC source has
# to skip (CFM-only imports with no 68k stub).  PowerPC CFM only.
add_application(PPCTextColor
	probe.c
	CREATOR "CLtc"
	)
set_target_properties(PPCTextColor PROPERTIES
	COMPILE_OPTIONS "-Wall;-Wno-multichar")
target_link_libraries(PPCTextColor TextEncodingConverter ColorSyncLib)
