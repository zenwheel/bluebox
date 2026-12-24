// swift-tools-version: 6.0
import PackageDescription

/// The package's own folder: the state header is passed by its full path.
let packageDir = String(#filePath.dropLast("/Package.swift".count))

let warnings: [CSetting] = [
    .unsafeFlags(["-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function",
                  "-Wno-missing-field-initializers", // tables leave trailing fields zero on purpose
                  "-Werror=int-conversion", // a host pointer passed as a guest address
                  // Every mutable static in a state section, and the tracked
                  // allocator declared (Sources/CCore/state/bbstate.h).
                  "-include", packageDir + "/Sources/CCore/state/bbstate.h"]),
    // glibc hides POSIX/BSD declarations (strdup, localtime_r, MAP_ANON) under strict C17,
    // and the XSI and GNU ones (nftw, posix_openpt, dladdr) without _GNU_SOURCE.
    .define("_DEFAULT_SOURCE"),
    .define("_GNU_SOURCE", .when(platforms: [.linux])),
]

/// The native SDK's C (Sources/BlueBoxSDK): the same warnings, but outside
/// the state sections (a native program cannot be hibernated, and its
/// memory is the host's own).
let sdkWarnings: [CSetting] = [
    .unsafeFlags(["-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function",
                  "-Wno-missing-field-initializers", "-Werror=int-conversion"]),
    .define("_DEFAULT_SOURCE"),
    .define("_GNU_SOURCE", .when(platforms: [.linux])),
]

/// An app extension's program: only the API extensions may use, and
/// started by NSExtensionMain (its main.swift calls it).
let appExtension: (swift: [SwiftSetting], linker: [LinkerSetting]) = (
    [.unsafeFlags(["-application-extension"], .when(platforms: [.macOS]))],
    [.unsafeFlags(["-Xlinker", "-application_extension"], .when(platforms: [.macOS]))]
)

/// GTK 4's headers and libraries for HostGTK (and WebKitGTK 6.0's), as `pkg-config gtk4 gtk4-unix-print webkitgtk-6.0` gives
/// them on Debian and Ubuntu (either architecture), Fedora and Arch, without the
/// -pthread SwiftPM warns of when a pkgConfig system library passes it on.
let gtk4: (cflags: [String], libraries: [String]) = (
    ["/usr/include/gtk-4.0", "/usr/include/gtk-4.0/unix-print", "/usr/include/pango-1.0", "/usr/include/glib-2.0", "/usr/include/harfbuzz",
     "/usr/include/freetype2", "/usr/include/cairo", "/usr/include/pixman-1", "/usr/include/gdk-pixbuf-2.0",
     "/usr/include/graphene-1.0", "/usr/include/fribidi", "/usr/include/libpng16",
     "/usr/lib/aarch64-linux-gnu/glib-2.0/include", "/usr/lib/aarch64-linux-gnu/graphene-1.0/include",
     "/usr/lib/x86_64-linux-gnu/glib-2.0/include", "/usr/lib/x86_64-linux-gnu/graphene-1.0/include",
     "/usr/lib64/glib-2.0/include", "/usr/lib64/graphene-1.0/include",
     // Arch Linux (either architecture; packaging/arch/PKGBUILD)
     "/usr/lib/glib-2.0/include", "/usr/lib/graphene-1.0/include",
     // WebKitGTK 6.0 (Get Software's window, gtkweb.c) and the libsoup it names
     "/usr/include/webkitgtk-6.0", "/usr/include/libsoup-3.0"].flatMap { ["-isystem", $0] },
    ["gtk-4", "gio-2.0", "gobject-2.0", "glib-2.0", "graphene-1.0",
     // The native controls (gtkcontrols.c): titles set smaller, images by cairo.
     "pango-1.0", "cairo",
     // The screen saver's daemon and xscreensaver hack (idlewatch.c, x11hack.c):
     // Xlib with MIT-SCREEN-SAVER, and Wayland's client library for ext-idle-notify-v1.
     // The keyboard read apart from GTK's events (rawkeys.c): Wayland's, and XInput 2's raw keys.
     "X11", "Xss", "Xi", "wayland-client",
     // Get Software's web window (gtkweb.c): WebKitGTK 6.0, GTK 4's, and
     // libsoup for a response's headers, and JavaScriptCore's for a page's
     // script message (its own package's, a dependency of WebKitGTK's).
     "webkitgtk-6.0", "soup-3.0", "javascriptcoregtk-6.0"]
)

/// GStreamer 1.0's headers and libraries for the host video and sound
/// decoders on Linux (hostvideo_gst.c), as `pkg-config --cflags --libs
/// gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0` gives them on Debian
/// and Ubuntu (either architecture), Fedora and Arch; GLib comes with them.
/// -isystem keeps the headers' own warnings out of the warning-free build.
/// The decoding plugins (base, good, bad, libav) are run-time dependencies
/// of the packages (packaging/debian/control, packaging/arch/PKGBUILD).
let gstreamer: (cflags: [String], libraries: [String]) = (
    ["/usr/include/gstreamer-1.0", "/usr/include/glib-2.0",
     "/usr/lib/aarch64-linux-gnu/glib-2.0/include", "/usr/lib/x86_64-linux-gnu/glib-2.0/include",
     "/usr/lib64/glib-2.0/include", "/usr/lib/glib-2.0/include"].flatMap { ["-isystem", $0] },
    ["gstreamer-1.0", "gstapp-1.0", "gstvideo-1.0", "gobject-2.0", "glib-2.0"]
)

let package = Package(
    name: "bluebox",
    platforms: [.macOS(.v13)],
    products: [
        .executable(name: "bluebox", targets: ["bluebox"]),
        // The macOS screen saver's code (scripts/build-saver.sh makes the .saver).
        .library(name: "BlueBoxSaver", type: .dynamic, targets: ["BlueBoxSaver"]),
        // Blue Box.app's Quick Look extensions' programs (scripts/make-app.sh
        // makes each the .appex in Contents/PlugIns).
        .executable(name: "BlueBoxThumbnails", targets: ["BlueBoxThumbnails"]),
        .executable(name: "BlueBoxPreview", targets: ["BlueBoxPreview"]),
        // The native SDK (M11, docs/SDK.md) and its samples.
        .library(name: "BlueBoxSDK", targets: ["BlueBoxSDK"]),
        // A native program linking this runs in windows on the shell's host.
        .library(name: "BlueBoxSDKWindowed", targets: ["BlueBoxSDKWindowed"]),
        // Swift conveniences over the SDK's C (Pascal strings, errors as
        // throws, Rect and Point, closures for UPPs).
        .library(name: "BlueBoxSDKSwift", targets: ["BlueBoxSDKSwift"]),
        .executable(name: "SDKTextEdit", targets: ["SDKTextEdit"]),
        .executable(name: "SDKSketch", targets: ["SDKSketch"]),
        .executable(name: "SDKFetch", targets: ["SDKFetch"]),
    ],
    dependencies: [
        // Software updates for Blue Box.app's shell (macOS only).
        .package(url: "https://github.com/sparkle-project/Sparkle", exact: "2.10.0"),
    ],
    targets: [
        // Guest memory arena, logging, generated low-memory and struct definitions.
        .target(name: "CCore", cSettings: warnings),
        // 68020 interpreter.
        .target(name: "CPU68K", dependencies: ["CCore"], cSettings: warnings),
        // PowerPC interpreter (32-bit user mode).
        .target(name: "CPUPPC", dependencies: ["CCore"], cSettings: warnings),
        // AppleDouble, MacBinary, resource fork parsing and decompression (host side).
        .target(name: "ForkStore", dependencies: ["CCore"], cSettings: warnings,
                // Disk images' codecs (diskcodec.c): zlib, Apple's Compression framework (LZFSE
                // and LZMA) on macOS, and dlopen for bzip2, LZMA and LZFSE on Linux.
                linkerSettings: [.linkedLibrary("z"), .linkedLibrary("compression", .when(platforms: [.macOS])),
                                 .linkedLibrary("dl", .when(platforms: [.linux])),
                                 .linkedLibrary("pthread", .when(platforms: [.linux])),
                                 // The GPU key search for encrypted disk images: Metal (diskcrypt_metal.m)
                                 // on macOS, a compute shader on a surfaceless EGL context (diskcrypt_glcompute.c)
                                 // on Linux.
                                 .linkedFramework("Metal", .when(platforms: [.macOS])),
                                 .linkedFramework("Foundation", .when(platforms: [.macOS])),
                                 .linkedLibrary("EGL", .when(platforms: [.linux])),
                                 .linkedLibrary("OpenGL", .when(platforms: [.linux]))]),
        // Trap dispatch and the Toolbox managers.
        // MACE 3:1 and 6:1 decoding, from FFmpeg: this target alone is LGPL 2.1+.
        .target(name: "MACE", cSettings: [.define("_DEFAULT_SOURCE", .when(platforms: [.linux]))]),
        // Sorenson Video 1 and 3 and QDesign Music 1 and 2 decoding, from FFmpeg: this target alone is LGPL 2.1+.
        // (Its decoders read their tables and pictures through other types, as FFmpeg does, and
        // leave out parentheses around shifts' sums, as FFmpeg's own build lets them; the
        // *_template.c files are included by the others, not built alone.)
        .target(name: "FFDecoders", exclude: ["README.md", "COPYING.LGPLv2.1", "bit_depth_template.c",
                                              "h264pred_template.c", "hpel_template.c", "pel_template.c",
                                              "videodsp_template.c"],
                cSettings: [.unsafeFlags(["-fno-strict-aliasing", "-Wno-shift-op-parentheses"]),
                            // glibc's M_SQRT1_2 and the like, as Darwin's math.h gives them
                            .define("_DEFAULT_SOURCE", .when(platforms: [.linux]))],
                linkerSettings: [.linkedLibrary("z")]), // zlib: SVQ3's watermark
        // SGI's polygon tessellator, for GLU (glu.c): this target alone is SGI Free Software License B 2.0.
        .target(name: "GLUTess", exclude: ["README.md", "LICENSE.FreeB", "priorityq-heap.c"],
                cSettings: [.headerSearchPath("."), .define("_DEFAULT_SOURCE", .when(platforms: [.linux]))]),
        .target(name: "Toolbox", dependencies: ["CCore", "CPU68K", "CPUPPC", "ForkStore", "MACE", "FFDecoders", "GLUTess"],
                cSettings: warnings + [.unsafeFlags(gstreamer.cflags, .when(platforms: [.linux]))],
                linkerSettings: [.linkedLibrary("resolv"), // the resolver: Open Transport's DNS queries
                                 // Unicode character properties (os9left_text.c): the host's ICU
                                 .linkedLibrary("icucore", .when(platforms: [.macOS])),
                                 .linkedLibrary("icuuc", .when(platforms: [.linux])),
                                 // and collation (hostuc.c's ucol): the host's text services on Linux
                                 .linkedLibrary("icui18n", .when(platforms: [.linux])),
                                .linkedLibrary("z"), // zlib: QuickTime 3's compressed movie headers
                                .linkedLibrary("sqlite3"), // the catalog (catalog.c)
                                 // EtherTalk: an interface's own Ethernet address
                                 .linkedFramework("IOKit", .when(platforms: [.macOS])),
                                 .linkedFramework("CoreFoundation", .when(platforms: [.macOS])),
                                 // QuickDraw 3D and RAVE, drawn with Metal (r3d_metal.m)
                                 .linkedFramework("Metal", .when(platforms: [.macOS])),
                                 // and on Linux with OpenGL, through EGL without a display (r3d_gl.c)
                                 .linkedLibrary("EGL", .when(platforms: [.linux])),
                                 .linkedLibrary("OpenGL", .when(platforms: [.linux])),
                                 // JPEG for QuickTime's Photo-JPEG on Linux (hostjpeg.c; ImageIO on macOS)
                                 .linkedLibrary("jpeg", .when(platforms: [.linux])),
                                 // and PNG, the host's still images on Linux (hostimage_linux.c)
                                 .linkedLibrary("png", .when(platforms: [.linux])),
                                 // QuickTime's video and sound codecs Blue Box has none of its own
                                 // for, on GStreamer on Linux (hostvideo_gst.c; VideoToolbox etc. below on macOS)
                                 ] + gstreamer.libraries.map { .linkedLibrary($0, .when(platforms: [.linux])) } + [
                                 // The screen shown by the GPU (present_metal.m)
                                 .linkedFramework("QuartzCore", .when(platforms: [.macOS])),
                                 .linkedFramework("Foundation", .when(platforms: [.macOS])),
                                 // QuickTime's codecs Blue Box has none of its own for (hostvideo_apple.m)
                                 .linkedFramework("VideoToolbox", .when(platforms: [.macOS])),
                                 .linkedFramework("CoreMedia", .when(platforms: [.macOS])),
                                 .linkedFramework("CoreVideo", .when(platforms: [.macOS])),
                                 .linkedFramework("AudioToolbox", .when(platforms: [.macOS])),
                                 .linkedFramework("ImageIO", .when(platforms: [.macOS])),
                                 // vecLib's FFTs, convolutions and BLAS (veclib.c)
                                 .linkedFramework("Accelerate", .when(platforms: [.macOS])),
                                 // Word and OpenDocument text read for the Translation Manager (hosttext_apple.m)
                                 .linkedFramework("AppKit", .when(platforms: [.macOS])),
                                 .linkedFramework("CoreGraphics", .when(platforms: [.macOS]))]),
        // Classic files on the host, on ForkStore alone: Finder icons from bundles, Finder
        // information, labels, aliases, MacBinary and native forks, Quick Look's pages.
        .target(name: "ClassicFiles", dependencies: ["ForkStore", "CCore"]),
        // Sound where the host has no AVAudioEngine (Linux): the Sound Manager's channels
        // mixed in C and played, and the microphone captured, through PipeWire; music on
        // FluidSynth, mixed in with them; the MIDI Manager's ports on the ALSA sequencer.
        // Each library is opened when first wanted (dlopen), so only its headers are needed
        // to build (and without them, that part is left out).
        .target(name: "HostSound",
                cSettings: sdkWarnings + [.unsafeFlags(["-I/usr/include/pipewire-0.3", "-I/usr/include/spa-0.2"],
                                                       .when(platforms: [.linux]))],
                linkerSettings: [.linkedLibrary("dl", .when(platforms: [.linux]))]),
        // Linux printing (linuxprint): cairo and fontconfig draw the pages into PDF,
        // libcups prints them (macOS uses CoreGraphics and AppKit instead).
        .systemLibrary(name: "CCairo", providers: [.apt(["libcairo2-dev"])]),
        .systemLibrary(name: "CCups", providers: [.apt(["libcups2-dev"])]),
        // Host-side helpers: Finder icons and document types, keyboard layouts, printing to PDF.
        .target(name: "BlueBoxHost", dependencies: ["ClassicFiles", "Toolbox", "ForkStore", "CCore", "HostSound",
                                                    .target(name: "CCairo", condition: .when(platforms: [.linux])),
                                                    .target(name: "CCups", condition: .when(platforms: [.linux]))]),
        // The shell: the command line's commands (run, import, install, apps,
        // rsrc, inspect ...), the windowed hosts, the launcher and its
        // settings, as a library the `bluebox` executable and native
        // programs' windowed runs (BlueBoxSDKWindowed) link.
        // Sparkle is weakly linked: the program also runs on its own, outside
        // Blue Box.app (copied onto the PATH), where there is no framework;
        // in the app it is found in Contents/Frameworks.
        // The Linux host (M12): the host's C over GTK 4 (libgtk-4-dev; empty
        // elsewhere), its statics the host's, outside the state sections.
        .target(name: "HostGTK", dependencies: ["Toolbox", "ForkStore", "CCore"],
                cSettings: sdkWarnings + [.unsafeFlags(gtk4.cflags, .when(platforms: [.linux]))],
                linkerSettings: gtk4.libraries.map { .linkedLibrary($0, .when(platforms: [.linux])) }),
        .target(name: "BlueBoxShell",
                dependencies: ["BlueBoxHost", "Toolbox", "ForkStore", "CCore",
                               .target(name: "HostGTK", condition: .when(platforms: [.linux])),
                               .product(name: "Sparkle", package: "Sparkle",
                                        condition: .when(platforms: [.macOS]))],
                linkerSettings: [// Get Software's web window (WebWindow.swift)
                                 .linkedFramework("WebKit", .when(platforms: [.macOS])),
                                 .unsafeFlags(["-Xlinker", "-weak_framework", "-Xlinker", "Sparkle",
                                               "-Xlinker", "-rpath", "-Xlinker", "@executable_path/../Frameworks"],
                                              .when(platforms: [.macOS]))]),
        // Command-line tool: BlueBoxShell's main.
        .executableTarget(name: "bluebox", dependencies: ["BlueBoxShell"]),
        // Blue Box After Dark.saver: After Dark modules as a macOS screen saver
        // (macOS only; empty elsewhere).
        .target(name: "BlueBoxSaver", dependencies: ["Toolbox", "ForkStore", "CCore", "BlueBoxHost", "ClassicFiles"],
                swiftSettings: [.swiftLanguageMode(.v5)],
                linkerSettings: [.linkedFramework("ScreenSaver", .when(platforms: [.macOS]))]),
        // The Quick Look extensions (macOS only; empty elsewhere): classic files'
        // icons as thumbnails (ClassicFiles alone, so it stays small), and
        // previews whose pictures and sounds Blue Box's own decoders read.
        .executableTarget(name: "BlueBoxThumbnails", dependencies: ["ClassicFiles", "ForkStore", "CCore"],
                          swiftSettings: appExtension.swift, linkerSettings: appExtension.linker),
        .executableTarget(name: "BlueBoxPreview", dependencies: ["BlueBoxHost", "ClassicFiles", "Toolbox", "ForkStore", "CCore"],
                          swiftSettings: appExtension.swift, linkerSettings: appExtension.linker),
        // The native SDK: the Toolbox for native 64-bit programs (docs/SDK.md),
        // its shims generated by Generators/sdk.py.
        .target(name: "BlueBoxSDK", dependencies: ["Toolbox", "ForkStore", "CPU68K", "CCore"],
                // Textual includes of the core's headers: its module would bring in
                // tb_internal.h, whose constants have the public header's names.
                cSettings: sdkWarnings + [.unsafeFlags(["-fno-modules"])]),
        // Windowed runs: the shell's host handed to BBRun before main
        // (BlueBoxShell's NativeRun.swift).
        .target(name: "BlueBoxSDKWindowed", dependencies: ["BlueBoxSDK", "BlueBoxShell"], cSettings: sdkWarnings),
        // The Swift overlay (docs/SDK.md): the C API re-exported, with
        // Swift's conveniences beside it.
        .target(name: "BlueBoxSDKSwift", dependencies: ["BlueBoxSDK"], swiftSettings: [.swiftLanguageMode(.v5)]),
        // Its samples: a text editor in C, a drawing program in Swift, an
        // HTTP downloader in C (Open Transport, Standard File, the File
        // Manager), each windowed or headless.
        .executableTarget(name: "SDKTextEdit", dependencies: ["BlueBoxSDK", "BlueBoxSDKWindowed"], path: "Samples/SDKTextEdit",
                          cSettings: sdkWarnings),
        .executableTarget(name: "SDKSketch", dependencies: ["BlueBoxSDKSwift", "BlueBoxSDKWindowed"], path: "Samples/SDKSketch",
                          swiftSettings: [.swiftLanguageMode(.v5)]),
        .executableTarget(name: "SDKFetch", dependencies: ["BlueBoxSDK", "BlueBoxSDKWindowed"], path: "Samples/SDKFetch",
                          cSettings: sdkWarnings + [.unsafeFlags(["-Wno-four-char-constants"])]),
        // The native SDK's tests, in C (the test target's Swift sees Carbon's
        // classic names too).
        .target(name: "SDKTestSupport", dependencies: ["BlueBoxSDK", "Toolbox"], path: "Tests/SDKTestSupport",
                cSettings: sdkWarnings + [.unsafeFlags(["-fno-modules", "-Wno-four-char-constants"])]),
        // The Swift overlay's checks, its import kept internal (the test
        // target's Swift sees Carbon).
        .target(name: "SDKSwiftTestSupport", dependencies: ["BlueBoxSDKSwift", "SDKTestSupport"],
                path: "Tests/SDKSwiftTestSupport", swiftSettings: [.swiftLanguageMode(.v5)]),
        // Runner for the SingleStepTests CPU vectors (test-only).
        .target(name: "CPUTestSupport", dependencies: ["CPU68K", "CCore"], path: "Tests/CPUTestSupport",
                cSettings: warnings),
        // Blue Box.app's scripting (the shell's dictionary and its commands),
        // driven in-process with Apple events.
        .testTarget(name: "ShellTests", dependencies: ["BlueBoxShell", "BlueBoxHost", "Toolbox", "ForkStore",
                                                   .target(name: "HostGTK", condition: .when(platforms: [.linux]))],
                    swiftSettings: [.swiftLanguageMode(.v5)]),
        // Tests touch C globals (one guest arena per process) and run serialized.
        .testTarget(name: "ToolboxTests",
                    dependencies: ["Toolbox", "ForkStore", "CPU68K", "CPUPPC", "CCore", "CPUTestSupport", "BlueBoxHost", "MACE",
                                   "FFDecoders", "ClassicFiles", "HostSound",
                                   "BlueBoxSaver", "SDKTestSupport", "SDKSwiftTestSupport",
                                   .target(name: "HostGTK", condition: .when(platforms: [.linux]))],
                    swiftSettings: [.swiftLanguageMode(.v5)]),
    ],
    cLanguageStandard: .c17
)
