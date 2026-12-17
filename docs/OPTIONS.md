# Known programs' options

<!-- Generated from Sources/BlueBoxHost/Compatibility.swift by `bluebox compat-matrix --markdown`; do not edit. Regenerate: .build/release/bluebox compat-matrix --markdown > docs/OPTIONS.md -->

Some programs need a value of an option other than Blue Box's default: a game that refuses to run in millions of colours, one written for a Mac Plus's screen or speed.  The programs Blue Box knows get that value with no setting, by their creator and version (the 'vers' 1 resource's; "any" is every version, and a program without one), or a desk accessory's name.  Their own setting (`bluebox set`) or the run's option still wins; `bluebox set <app>` and the shell say when a value comes from here.  A program not listed that stops for want of another value says which (`try bluebox set ...`) when it stops, and `bluebox report <app> <option> <value> --why <text>` prints a report of it, with the row it would make.

## Options

| Option | Set with | A known value applies |
| --- | --- | --- |
| depth | `bluebox set <app> depth <value>` | when neither the program's setting nor --depth chooses one and the default's (32) is not one it runs at |
| machine | `bluebox run <app> --machine <value>` | unless a machine or processor is chosen (--machine, --cpu, or a cpu setting) |
| cpu | `bluebox set <app> cpu <value>` | unless a processor is chosen (--cpu or a cpu setting) |
| timing | `bluebox set <app> timing <value>` | unless the program's own setting or --timing chooses one (over the defaults') |
| screen | `bluebox set <app> screen <value>` | unless a screen size is set or given, the display setting is rootless, or it resumes |
| addressing | `bluebox set <app> addressing <value>` | unless addressing or a machine is chosen (instead of what the SIZE resource says) |
| grace-area | `bluebox set <app> grace-area <value>` | unless a grace-area setting or --grace-area chooses one (else 16 bytes) |
| rave-engine | `bluebox set <app> rave-engine <value>` | unless a rave-engine setting or --rave-engine chooses one |
| system | `bluebox set <app> system <value>` | unless a system setting or --gestalt sysv= chooses one (7.1 for 68k programs, 9.2.2 for PowerPC ones) |
| appearance | `bluebox set <app> appearance <value>` | unless an appearance setting or --appearance chooses one (bw on the whole screen, native rootless) |
| carbonlib | `bluebox set <app> carbonlib <value>` | unless a carbonlib setting or --gestalt cbon= chooses one (1.6) |
| quicktime | `bluebox set <app> quicktime <value>` | unless a quicktime setting or --gestalt qtim= chooses one (4.1.2) |
| translate-documents | `bluebox set <app> translate-documents <value>` | unless a translate-documents setting chooses (on: documents of kinds it doesn't open translated first) |
| power-mac | `bluebox set <app> power-mac <value>` | unless a power-mac setting, --power-mac or --no-power-mac chooses, or a 68k processor or Mac is (on, the default: a 68k program runs on a Power Mac, Mixed Mode and PowerPC code beside its own; off: a 68k Mac) |
| placed-windows | `bluebox set <app> placed-windows <value>` | on Linux, rootless on Wayland, unless a placed-windows setting chooses (else the whole screen once two windows without title bars show) |
| stdfile | `bluebox set <app> stdfile <value>` | unless a stdfile setting chooses (else auto: System 7's classic dialog for a program that installs a dialog hook or filter or has its own dialog, the host's panels for the rest) |

## Programs

| Program | Creator | Version | Option | Value | Why |
| --- | --- | --- | --- | --- | --- |
| 3D Molecules 0.1 | `MOL∆` | any | machine | plus | its offscreen bitmaps are NewPtr(21888), the Plus's screen, and the one it draws into is the screen's row bytes times its rows in 16 bits, NewPtr(0) on a 1024 by 768 screen: EraseRect went over the heap |
| Apple System Profiler 1.2.1 (Mac OS 8.1's) | `prfc` | any | system | 8.1 | "requires Mac OS version 7.5.2 or later" and quits |
| BBEdit Lite 6.1 for OS X | `R*ch` named "BBEdit Lite 6.1 for OS X" | any | system | 10.1 | a Carbon program that "requires Mac OS X" and quits below it; as 10.1 it runs on CarbonLib's calls (its Mac OS 9 copy beside it is another program) |
| Beyond The Wall (1996) | `PJ93` named "Wall4" | any | quicktime | 2.5 | its check refuses any QuickTime whose version has a bug-fix digit (4.1.2, 3.0.2): "Your computer needs QuickTime 2.0 (or greater)" |
| Beyond The Wall (1996) | `PJ93` named "Wall5" | any | quicktime | 2.5 | its check refuses any QuickTime whose version has a bug-fix digit (4.1.2, 3.0.2): "Your computer needs QuickTime 2.0 (or greater)" |
| Beyond The Wall (1996) | `PJ93` named "Wall8" | any | quicktime | 2.5 | its check refuses any QuickTime whose version has a bug-fix digit (4.1.2, 3.0.2): "Your computer needs QuickTime 2.0 (or greater)" |
| Blind Watchmaker (1987) | `DAWK` | any | machine | plus | its offscreen bitmaps are the screen's size, one bit deep; a 1024 by 768 screen's don't fit its heap, and its first CopyBits went through the nil one over the A-line vector |
| Brickles | `BRKL` | any | placed-windows | screen | its field and three score boxes are four windows without title bars side by side; on Wayland each went where the desktop put it, the scores away from the field |
| BS's Flying Circus | `BSFC` | any | depth | 16 (when not at 16) | alert 130 ("Couldn't switch monitor to a usable resolution") and quits at any depth but thousands of colours |
| BS's Flying Circus | `BSFC` | any | rave-engine | ati | blends its trees, fire and smoke by their alpha only on ATI's engine; on others it leaves RAVE's premultiplied blending, and they draw in white or orange boxes |
| Bugdom | `BalZ` | any | rave-engine | ati | its whole 640x358 view, normal textures and fog only with ATI's engine |
| Chrystar Demo | `CRYS` | any | depth | 8 (when not at 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| Chrystar Demo | `CRYS` | any | screen | 640x480 | its table of the screen's rows, kept in its code, has room for 480; a taller screen's ran over the code after it and the program jumped into the wreck (an F-line stop) |
| DataViz FileView 9.0 (1997) | `DVFV` | any | translate-documents | off | a viewer of any file: it shows a document's own text, kind and creator and what MacLinkPlus makes of it, which a translated copy (a GIF made a Windows metafile) hides |
| Diamonds | `DIA2` | any | depth | 8 (when not at 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| Down Hill Racer (1986) | `SHAP` | any | machine | plus | times itself by the Plus: divides by the ticks a frame takes |
| Down Hill Racer (1986) | `SHAP` | any | timing | accurate | divides by the ticks a frame takes, zero at the host's speed |
| File List+ 1.0b1 (1991) | `FILI` | any | addressing | 24 | its SIZE says 32-bit clean, but it keeps a flag in its dialog pointer's high byte; in 32-bit mode the dialog calls write through 0x08xxxxxx and over its stack |
| Find File 1.1.3 (Mac OS 8.1's) | `fndf` | any | system | 8.1 | below 7.5 it warns it "was not designed to work on earlier systems" and then reports error -5550 |
| Finder 8.0 to 9.2 | `MACS` type `FNDR` | 8.0- | appearance | platinum | Mac OS 8's and 9's Finders were drawn in the Appearance Manager's Platinum, which their windows, list views and About This Computer are laid out for |
| Firefall Demo 1.0b (1995) | `FirE` | any | grace-area | 32 | its demo's 'snd ' resources are empty, and it writes a sample rate 28 bytes into each |
| GestLabXCapt 1.0 | `gLaß` | any | system | 10.1 | "GestLabXCapt requires Mac OS X" and quits; as 10.1 it captures the screen and asks where to save it |
| Giffer 1.1.2 | `Bozo` | 1.1.2 | depth | 8 (when not at 1, 2, 4, 8) | its about box's animation takes Random() modulo 1 << pixel size, which is 0 in 16-bit arithmetic at 32 bits (divide by zero) |
| Glider 4 Room Editor | `GLed` | any | depth | 4 (when not at 1, 4) | refuses other depths ("set your monitor to 256 colors") and quits |
| Glypha 3.0 (1990) | `sd09` | any | machine | se | Fastest, its default speed, is as fast as it draws |
| Glypha 3.0 (1990) | `sd09` | any | timing | accurate | Fastest, its default speed, waits for nothing and ran far too fast |
| Glypha II | `sD09` | any | depth | 4 (when not at 4) | refuses other depths ("set your monitor to 256 colors") and quits |
| IPNetMonitor 68K 2.3a (1999) | `MIPR` | 2.3 | addressing | 24 | its Monitor window's StNewResource is a byte bigger than the room its FinishCreateSelf leaves, and its flag byte lands on the saved frame pointer's high byte; in 32-bit mode the window's FinishCreate then ran through 0x01xxxxxx and jumped to 0 |
| King's Quest (Sierra AGI, 1987) | `EMO1` | any | depth | 1 (when not at 1) | draws the game into the screen itself, a bit a pixel; at any other depth its pictures came out as narrow stripes of coloured garbage |
| King's Quest (Sierra AGI, 1987) | `EMO1` | any | screen | 512x342 | draws the game into the screen in rows of 64 bytes, the Plus's, whatever its row bytes: on a wider screen the picture came out cut in two, over the menu bar |
| King's Quest II (Sierra AGI 1.50) | `EMO2` | any | depth | 4 (when not at 1, 4) | draws the game into the screen itself, in 16 colours on a colour card, else a bit a pixel; at any other depth it says it "only runs in 16-color, or 2-color mode" (or drew garbage) |
| King's Quest II (Sierra AGI 1.50) | `EMO2` | any | addressing | 32 | takes the screen for a colour card's, and draws in 16 colours, only when its address is in NuBus slot space (above $F0000000), as a Mac II's card was in 32-bit mode; at Blue Box's 24-bit screen, $B00000, it drew a bit a pixel into the colour screen, as garbage |
| King's Quest III (Sierra AGI 1.52) | `EMO3` | any | depth | 4 (when not at 1, 4) | draws the game into the screen itself, in 16 colours on a colour card, else a bit a pixel; at any other depth it says it "only runs in 16-color, or 2-color mode" (or drew garbage) |
| King's Quest III (Sierra AGI 1.52) | `EMO3` | any | addressing | 32 | takes the screen for a colour card's, and draws in 16 colours, only when its address is in NuBus slot space (above $F0000000), as a Mac II's card was in 32-bit mode; at Blue Box's 24-bit screen, $B00000, it drew a bit a pixel into the colour screen, as garbage |
| LAZlife 2.0c (1987) | `LAZH` | any | machine | plus | on the big colour screen its Go writes past its blocks and runs into an F-line word |
| Leisure Suit Larry 1 (Sierra AGI) | `EMOL` | any | depth | 1 (when not at 1) | draws the game into the screen itself, a bit a pixel; at any other depth its pictures came out as narrow stripes of coloured garbage |
| Leisure Suit Larry 1 (Sierra AGI) | `EMOL` | any | screen | 512x342 | on a bigger screen its close-ups ("speak to girl") draw past its globals into its jump table, and it jumped into the pixels; on 640x480 it stopped at its start |
| Live Channel Lite | `CHAn` | any | carbonlib | 1.4 | "Version 1.1 to 1.4 required" of CarbonLib; it then wants an ATI Rage card |
| Lunar Rescue | `LUNR` | any | machine | plus | its offscreen bitmap is NewPtr(21888), the Plus's screen, drawn into with the screen's row bytes and rows |
| MacDump V2.1 (1990) | `MDMP` | any | addressing | 32 | has no SIZE resource, so it runs in 24-bit mode; a loop in its CODE 2 fills 12 bytes past an 8-byte handle, over the next block's header before FSDispatch in a 24-bit heap, where the blocks abut; a 32-bit heap's slack keeps that header whole |
| MacDump V2.1 (1990) | `MDMP` | any | grace-area | 32 | a loop in its CODE 2 fills 12 bytes past an 8-byte handle; in 32-bit mode the default 16-byte grace is just consumed, so the wider grace keeps clear margin off the next block's header |
| MacPaint 1.x (1984-85) | `MPNT` named "MacPaint" | any | machine | plus | on the default Mac it runs into its stack after ShieldCursor, its first stroke; MacPaint 2.0 (named so) runs on either |
| MacWrite 4.5 (1985) | `MACA` named "MacWrite 4.5" | any | machine | plus | its TRAP #4 handler drops the status word and returns with RTS, a 68000's exception frame; a later processor's has a format word more, and the return went to address $40 (MacWrite 4.6 was the release for the Mac II) |
| MacWrite 4.5 (1985) | `MACA` named "MacWrite" | any | machine | plus | its TRAP #4 handler drops the status word and returns with RTS, a 68000's exception frame; a later processor's has a format word more, and the return went to address $40 (MacWrite 4.6 was the release for the Mac II) |
| MazeWars (1986) | `????` named "MazeWars" | any | machine | plus | its AppleTalk calls return through MOVE SR,-(SP) and RTE, a 68000's frame; a later processor's RTE takes a format word more, and it jumped to an address in a register it had just popped wrongly |
| Mille Bornes | `&Mil` | any | depth | 8 (when not at 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| Nanosaur | `NanO` | any | rave-engine | ati | fog only with ATI's engine, else its terrain ends at a hard edge, and alert 401 |
| Note Pad 7.5 (Mac OS 8.1's) | `npdt` | 7.5- | system | 8.1 | Mac OS 8.1's Note Pad stops with "requires System 7.5" below it |
| Oh No! More Lemmings | `Psod` | any | depth | 8 (when not at 1, 2, 4, 8) | takes any depth above 1 for 8 bits, its sprites drawn a byte a pixel into 32-bit buffers, past their ends |
| Orion 1.82 (1988) | `RPM*` | any | machine | se | takes the port InitWindows leaves current for a GrafPort; with Color QuickDraw that is the colour port, and the bitmap it builds from the pixel map's handle sent it clearing all of memory |
| PaintScroll 1.0 (1986) | `SP  ` | any | machine | plus | draws on the Plus's 512×342 one-bit screen itself, rows of 64 bytes from ScrnBase |
| Pararena 1.x (1990-91) | `sd21` | any | timing | accurate | Fastest, its default speed, waits for nothing: about 27 frames a second on a Plus, 60 or more at the host's speed |
| PcConverter X 2.1.0 | `PcCo` named "PcConverter X" | any | system | 10.1 | "this version of PcConverter requires MacOS X"; as 10.1 its menus walk (the PcConverter beside it, the same creator, is the Mac OS 9 one) |
| Police Quest (Sierra AGI 1.50) | `EMOP` | any | depth | 4 (when not at 1, 4) | draws the game into the screen itself, in 16 colours on a colour card, else a bit a pixel; at any other depth it says it "only runs in 16-color, or 2-color mode" (or drew garbage) |
| Police Quest (Sierra AGI 1.50) | `EMOP` | any | addressing | 32 | takes the screen for a colour card's, and draws in 16 colours, only when its address is in NuBus slot space (above $F0000000), as a Mac II's card was in 32-bit mode; at Blue Box's 24-bit screen, $B00000, it drew a bit a pixel into the colour screen, as garbage |
| Prince of Persia | `PoƒP` | any | depth | 8 (when not at 1, 2, 4, 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| RobotArm | `RARM` | any | machine | plus | its offscreen bitmap's size is the screen's row bytes times its rows in 16 bits, NewPtr(0) on a 1024 by 768 screen |
| Russian Spell Check 6.65 (1997) | `CASP` | any | addressing | 32 | stores past a 64-byte block of its globals, over the next block's header: harmless in a 32-bit heap, over the block's size in a 24-bit one |
| S.C. Out | `KIRI` | any | depth | 8 (when not at 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| Sail Away | `SAIL` | any | depth | 8 (when not at 1, 2, 4, 8) | depth × 3600 in 16-bit arithmetic overflows (TRAPV) above 8 bits |
| Scrapbook 7.5 (Mac OS 8.1's) | `sbkt` | 7.5- | system | 8.1 | Mac OS 8.1's Scrapbook stops with "requires System 7.5" below it |
| Slider | `RWπ=` | any | depth | 8 (when not at 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| Solarian II | `ßø¬¢` | any | depth | 8 (when not at 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| Space Gypsy | `∆nL∫` | any | depth | 8 (when not at 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| Space Joust | `ScJs` | any | depth | 8 (when not at 1, 2, 4, 8, 16) | depth × screen width in 16-bit arithmetic wraps at 32 bits on a 1024-wide screen, and its offscreen bitmap then points at low memory |
| Space Quest (Sierra AGI, 1987) | `EMOS` | any | depth | 1 (when not at 1) | draws the game into the screen itself, a bit a pixel; at any other depth its pictures came out as narrow stripes of coloured garbage |
| Space Quest (Sierra AGI, 1987) | `EMOS` | any | screen | 512x342 | draws the game into the screen in rows of 64 bytes, the Plus's, whatever its row bytes: on a wider screen the picture came out cut in two, over the menu bar |
| Space Quest II (Sierra AGI 1.51) | `EMOV` | any | depth | 4 (when not at 1, 4) | draws the game into the screen itself, in 16 colours on a colour card, else a bit a pixel; at any other depth it says it "only runs in 16-color, or 2-color mode" (or drew garbage) |
| Space Quest II (Sierra AGI 1.51) | `EMOV` | any | addressing | 32 | takes the screen for a colour card's, and draws in 16 colours, only when its address is in NuBus slot space (above $F0000000), as a Mac II's card was in 32-bit mode; at Blue Box's 24-bit screen, $B00000, it drew a bit a pixel into the colour screen, as garbage |
| Spectre 1.0 | `Spec` | any | depth | 8 (when not at 1, 4, 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| Spectre 1.1 (1.1d16) | `Spe2` | 1.0-1.9.9 | screen | 640x480 | the end-of-level statistics' numbers are drawn at the centred panel but also offset by the panel's own left edge, which is right only on a 640-wide screen |
| Spectre 1.1, Spectre Supreme | `Spe2` | any | depth | 8 (when not at 1, 4, 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| SS II | `Suπr` | any | depth | 8 (when not at 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| Star Flick | `chTS` | any | depth | 8 (when not at 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| Super Munchers | `SMUN` | any | depth | 8 (when not at 1, 2, 4, 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| SuperColumns | `MKDN` | any | depth | 8 (when not at 8) | refuses other depths ("set your monitor to 256 colors") and quits |
| T-Minus Ten 2.0 | `H3jD` | any | system | 7.5 | below System 7.5 ('sysv' $0711) it throws its "requires System 7.5" error at start-up, and its error report calls through a bad callback (CHK at $4038) |
| Talking Moose | desk accessory "Talking Moose" | any | depth | 1 (when not at 1) | draws itself into the screen, a bit a pixel, while it speaks |
| Talking Moose | desk accessory "Talking Moose" | any | cpu | 68000 | its Quick Stop reads the interrupted PC and return address from a 68000's interrupt stack (a 68020's has a format word after the PC) |
| The Legal Assistant 1.0w | `LEGA` | any | depth | 16 (when not at 1, 2, 4, 8, 16) | saves the screen in an offscreen pixmap whose 16-bit row bytes overflow at 1024 pixels in millions of colours, and CopyBits then writes from address 0 over its own code |
| Tomb Raider (Gold) | `TmbG` | any | rave-engine | ati | draws through RAVE only on ATI's engine, else in its own software |
| Tomb Raider II | `Tmb2` | any | rave-engine | ati | draws through RAVE only on ATI's engine, else in its own software |
| ToyBox 1.01 | `????` named "ToyBox 1.01" | any | depth | 8 (when not at 1, 2, 4, 8) | its offscreen buffer is a 400,000-byte pointer that CopyBits fills with the whole screen; on a 1024 by 768 screen, or one in thousands or millions of colours, it ran over the heap |
| ToyBox 1.01 | `????` named "ToyBox 1.01" | any | screen | 640x480 | its offscreen buffer is a 400,000-byte pointer that CopyBits fills with the whole screen; on a 1024 by 768 screen, or one in thousands or millions of colours, it ran over the heap |
| Wave 15 (1985) | `?z$"` | any | machine | plus | draws on the Plus's 512×342 one-bit screen itself, rows of 64 bytes from ScrnBase |
| WWWStat4Mac 1.0b3 (1995) | `HpJP` | 1.0 | cpu | 68040 | its PowerPC prefs reader, at the end of the file, returns the last character read again from its stack; the trailing blank lines of the prefs it writes itself then never end the loop (its 68k code reads them) |
