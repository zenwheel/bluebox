// `bluebox completions bash|zsh|fish`: tab completion for the shells, made
// from this system's command table (CommandSpec.swift): the commands, their
// options and each option's values, files or folders where they take them,
// and `bluebox set`'s settings and their values.  Programs and themes in
// the library come from `bluebox complete-words programs|themes` when the
// shell asks (a walk of the library's sidecars' Finder information, no
// resource forks read).

#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif
import Foundation
import ForkStore

/// bluebox completions SHELL: the script on standard output.
func completionsCommand(_ args: [String]) -> Never {
    guard args.count == 1, let script = completionScript(args[0]) else { usage() }
    print(script, terminator: "")
    exit(0)
}

/// The completion script for bash, zsh or fish (nil for another shell).
func completionScript(_ shell: String, linux: Bool = linuxBuild) -> String? {
    switch shell {
    case "bash": return bashCompletion(linux: linux)
    case "zsh": return zshCompletion(linux: linux)
    case "fish": return fishCompletion(linux: linux)
    default: return nil
    }
}

/// bluebox complete-words programs|themes [--library dir]: the names the
/// scripts offer, one a line (not for people; quick on a large library).
func completeWordsCommand(_ args: [String]) -> Never {
    var library = defaultLibrary()
    if args.count == 3 && args[1] == "--library" { library = args[2] }
    guard let what = args.first, args.count == 1 || args.count == 3 else { exit(2) }
    let roots: [String], types: [String]
    switch what {
    case "programs": (roots, types) = ([library, defaultDisk()], ["APPL"])
    case "themes": (roots, types) = ([library], ["thme", "Colr", "Acid"])
    default: exit(2)
    }
    let caches = (defaultJITCache() as NSString).deletingLastPathComponent
    // Named by the folders' FNV-1a hash (String's own hashValue differs from run to run).
    let hash = roots.joined(separator: "\n").utf8.reduce(UInt32(2_166_136_261)) { ($0 ^ UInt32($1)) &* 16_777_619 }
    let cache = caches + "/Completions/\(what)-\(String(hash, radix: 16))"
    for n in libraryNames(roots: roots, types: types, cache: cache) { print(n) }
    exit(0)
}

/// The names of the files under roots whose Finder type is one of types,
/// from their sidecars' Finder information alone, each once, sorted
/// (System Folders' left out).  With a cache file, kept there with the
/// folders' modification times and given from there while none changed
/// (a large library's thousands of sidecars are read only after a change).
func libraryNames(roots: [String], types: [String], cache: String? = nil) -> [String] {
    let fm = FileManager.default
    var folders: [String] = []
    func walkFolders(_ dir: String) {
        var st = stat()
        guard stat(dir, &st) == 0 else { return }
        #if canImport(Darwin)
        let mtime = st.st_mtimespec
        #else
        let mtime = st.st_mtim
        #endif
        folders.append("\(dir)\t\(mtime.tv_sec).\(mtime.tv_nsec)")
        guard let d = opendir(dir) else { return }
        defer { closedir(d) }
        while let e = readdir(d) {
            let name = direntName(e)
            if name != "." && name != ".." && e.pointee.d_type == UInt8(DT_DIR) { walkFolders(dir + "/" + name) }
        }
    }
    for root in roots { walkFolders(root) }
    let signature = folders.joined(separator: "\n") + "\n" + types.joined(separator: " ") + "\n\n"
    if let cache, let text = try? String(contentsOfFile: cache, encoding: .utf8), text.hasPrefix(signature) {
        return text.dropFirst(signature.count).split(separator: "\n").map(String.init)
    }
    let wanted = Set(types.map(fourCCValue))
    var names = Set<String>()
    for root in roots where fm.fileExists(atPath: root) {
        for rel in walkFiles(root) where !rel.hasPrefix("System Folder/") {
            let name = (rel as NSString).lastPathComponent
            guard name.hasPrefix("._") else { continue }
            let path = root + "/" + (rel as NSString).deletingLastPathComponent + "/" + name
            guard let type = sidecarType(path), wanted.contains(type) else { continue }
            names.insert(String(name.dropFirst(2)))
        }
    }
    let sorted = names.sorted()
    if let cache {
        try? fm.createDirectory(atPath: (cache as NSString).deletingLastPathComponent, withIntermediateDirectories: true)
        try? (signature + sorted.map { $0 + "\n" }.joined()).write(toFile: cache, atomically: true, encoding: .utf8)
    }
    return sorted
}

/// An AppleDouble sidecar's Finder type: entry 9's first four bytes, read
/// from the file's first kilobyte.
func sidecarType(_ path: String) -> UInt32? {
    guard let h = FileHandle(forReadingAtPath: path) else { return nil }
    defer { try? h.close() }
    let b = [UInt8]((try? h.read(upToCount: 1024)) ?? Data())
    func be(_ at: Int, _ n: Int) -> Int { b[at..<at + n].reduce(0) { $0 << 8 | Int($1) } }
    guard b.count >= 26, be(0, 4) == 0x0005_1607 else { return nil }
    for i in 0..<be(24, 2) {
        let e = 26 + i * 12
        guard e + 12 <= b.count else { return nil }
        if be(e, 4) == 9 {
            let at = be(e + 4, 4)
            return at + 4 <= b.count ? UInt32(be(at, 4)) : nil
        }
    }
    return nil
}

// MARK: - bash

private func bashCompletion(linux: Bool) -> String {
    let specs = commandSpecs(linux: linux)
    var cases = ""
    for c in specs {
        let argful = c.options.filter { $0.arg != .none }
        var prevCases = ""
        for o in argful {
            prevCases += "\t\t\(o.name)) \(bashAction(o.arg)); return ;;\n"
        }
        cases += """
        \t\(c.name))
        \t\topts='\(c.options.map(\.name).joined(separator: " "))'
        \t\targopts='\(argful.map(\.name).joined(separator: " "))'
        \t\tfirst='\(c.words.joined(separator: " "))'
        \t\toperands=\(bashKind(c.operands))
        \t\tcase $prev in
        \(prevCases)\t\tesac
        \t\t;;

        """
    }
    let settings = settingSpecs(linux: linux)
    var valueCases = ""
    for s in settings where !s.values.isEmpty {
        valueCases += "\t\t\t\(s.name)) _bluebox_words '\(s.values.joined(separator: " "))' ;;\n"
    }
    return """
    # bash completion for bluebox (made by `bluebox completions bash`)

    _bluebox_words() {
    \tlocal IFS=$' \\t\\n'
    \tCOMPREPLY=($(compgen -W "$1" -- "$cur"))
    }

    _bluebox_files() {
    \tif declare -F _filedir >/dev/null; then
    \t\t_filedir "$@"
    \telse
    \t\tcompopt -o filenames 2>/dev/null
    \t\tlocal IFS=$'\\n'
    \t\tif [ "$1" = -d ]; then
    \t\t\tCOMPREPLY=($(compgen -d -- "$cur"))
    \t\telse
    \t\t\tCOMPREPLY=($(compgen -f -- "$cur"))
    \t\tfi
    \tfi
    }

    # Names from the library (programs or themes), then files.
    _bluebox_library() {
    \t_bluebox_files
    \tlocal IFS=$'\\n' n
    \tcompopt -o filenames 2>/dev/null
    \tfor n in $(compgen -W "$(bluebox complete-words "$1" 2>/dev/null)" -- "$cur"); do
    \t\tCOMPREPLY+=("$n")
    \tdone
    }

    _bluebox() {
    \tlocal cur prev cword
    \tlocal -a words
    \tcur=${COMP_WORDS[COMP_CWORD]}
    \tprev=${COMP_WORDS[COMP_CWORD-1]}
    \twords=("${COMP_WORDS[@]}")
    \tcword=$COMP_CWORD
    \tCOMPREPLY=()
    \tif [ "$cword" -eq 1 ]; then
    \t\t_bluebox_words '\(specs.map(\.name).joined(separator: " "))'
    \t\treturn
    \tfi
    \tlocal opts argopts first operands
    \tcase ${words[1]} in
    \(cases)\t*) return ;;
    \tesac
    \tif [ "${words[1]}" = set ] && [ "$cword" -ge 3 ] && [[ $cur != -* ]]; then
    \t\t# set APP KEY VALUE ...: keys and values by turns after the program.
    \t\tlocal i n=0
    \t\tfor ((i = 3; i < cword; i++)); do
    \t\t\tif [ "${words[i]}" = --library ]; then i=$((i + 1)); else n=$((n + 1)); fi
    \t\tdone
    \t\tif [ $((n % 2)) -eq 0 ]; then
    \t\t\t_bluebox_words '\(settings.map(\.name).joined(separator: " "))'
    \t\telse
    \t\t\tcase $prev in
    \(valueCases)\t\t\tesac
    \t\tfi
    \t\treturn
    \tfi
    \tif [[ $cur == -* ]]; then
    \t\t_bluebox_words "$opts"
    \t\treturn
    \tfi
    \t# The command's first word (snapshots list, send odoc ...), until one is given.
    \tif [ -n "$first" ]; then
    \t\tlocal i given=
    \t\tfor ((i = 2; i < cword; i++)); do
    \t\t\tcase " $argopts " in
    \t\t\t*" ${words[i]} "*) i=$((i + 1)) ;;
    \t\t\t*) [[ ${words[i]} == -* ]] || given=1 ;;
    \t\t\tesac
    \t\tdone
    \t\tif [ -z "$given" ]; then
    \t\t\t_bluebox_words "$first"
    \t\t\treturn
    \t\tfi
    \tfi
    \tcase $operands in
    \tprogram) _bluebox_library programs ;;
    \tfolder) _bluebox_files -d ;;
    \tfile) _bluebox_files ;;
    \tesac
    }

    complete -F _bluebox bluebox

    """
}

private func bashKind(_ k: ArgKind) -> String {
    switch k {
    case .program: return "program"
    case .file, .snapshot, .theme: return "file"
    case .folder: return "folder"
    default: return "none"
    }
}

private func bashAction(_ k: ArgKind) -> String {
    switch k {
    case .file, .snapshot: return "_bluebox_files"
    case .folder: return "_bluebox_files -d"
    case .program: return "_bluebox_library programs"
    case .theme: return "_bluebox_library themes"
    case .words(let w): return "_bluebox_words '\(w.joined(separator: " "))'"
    case .text, .none: return ":"
    }
}

// MARK: - zsh

private func zshCompletion(linux: Bool) -> String {
    let specs = commandSpecs(linux: linux)
    var cases = ""
    for c in specs {
        let argful = c.options.filter { $0.arg != .none }
        var prevCases = ""
        for o in argful {
            prevCases += "\t\t\(o.name)) \(zshAction(o.arg)); return ;;\n"
        }
        cases += """
        \t\(c.name))
        \t\topts=(\(c.options.map { zshQuote($0.name) }.joined(separator: " ")))
        \t\targopts=(\(argful.map { zshQuote($0.name) }.joined(separator: " ")))
        \t\tfirst=(\(c.words.map(zshQuote).joined(separator: " ")))
        \t\toperands=\(bashKind(c.operands))
        \t\tcase $prev in
        \(prevCases)\t\tesac
        \t\t;;

        """
    }
    let settings = settingSpecs(linux: linux)
    var valueCases = ""
    for s in settings where !s.values.isEmpty {
        valueCases += "\t\t\t\(s.name)) compadd -- \(s.values.map(zshQuote).joined(separator: " ")) ;;\n"
    }
    return """
    #compdef bluebox
    # zsh completion for bluebox (made by `bluebox completions zsh`)

    _bluebox_library() {
    \tlocal -a names
    \tnames=(${(f)"$(bluebox complete-words $1 2>/dev/null)"})
    \tcompadd -a names
    \t_files
    }

    _bluebox() {
    \tlocal cur=${words[CURRENT]} prev=${words[CURRENT-1]}
    \tif (( CURRENT == 2 )); then
    \t\tcompadd -- \(specs.map { zshQuote($0.name) }.joined(separator: " "))
    \t\treturn
    \tfi
    \tlocal -a opts argopts first
    \tlocal operands
    \tcase ${words[2]} in
    \(cases)\t*) return ;;
    \tesac
    \tif [[ ${words[2]} == set && CURRENT -ge 4 && $cur != -* ]]; then
    \t\tlocal i n=0
    \t\tfor (( i = 4; i < CURRENT; i++ )); do
    \t\t\tif [[ ${words[i]} == --library ]]; then (( i++ )); else (( n++ )); fi
    \t\tdone
    \t\tif (( n % 2 == 0 )); then
    \t\t\tcompadd -- \(settings.map { zshQuote($0.name) }.joined(separator: " "))
    \t\telse
    \t\t\tcase $prev in
    \(valueCases)\t\t\tesac
    \t\tfi
    \t\treturn
    \tfi
    \tif [[ $cur == -* ]]; then
    \t\tcompadd -- $opts
    \t\treturn
    \tfi
    \tif (( ${#first} )); then
    \t\tlocal i given=
    \t\tfor (( i = 3; i < CURRENT; i++ )); do
    \t\t\tif (( ${argopts[(Ie)${words[i]}]} )); then
    \t\t\t\t(( i++ ))
    \t\t\telif [[ ${words[i]} != -* ]]; then
    \t\t\t\tgiven=1
    \t\t\tfi
    \t\tdone
    \t\tif [[ -z $given ]]; then
    \t\t\tcompadd -- $first
    \t\t\treturn
    \t\tfi
    \tfi
    \tcase $operands in
    \tprogram) _bluebox_library programs ;;
    \tfolder) _files -/ ;;
    \tfile) _files ;;
    \tesac
    }

    if [[ $funcstack[1] == _bluebox ]]; then
    \t_bluebox "$@"
    else
    \tcompdef _bluebox bluebox
    fi

    """
}

private func zshQuote(_ s: String) -> String {
    s.allSatisfy { $0.isLetter || $0.isNumber || "-_.:+/".contains($0) } ? s : "'\(s)'"
}

private func zshAction(_ k: ArgKind) -> String {
    switch k {
    case .file, .snapshot: return "_files"
    case .folder: return "_files -/"
    case .program: return "_bluebox_library programs"
    case .theme: return "_bluebox_library themes"
    case .words(let w): return "compadd -- " + w.map(zshQuote).joined(separator: " ")
    case .text, .none: return ":"
    }
}

// MARK: - fish

private func fishCompletion(linux: Bool) -> String {
    let specs = commandSpecs(linux: linux)
    let names = specs.map(\.name).joined(separator: " ")
    var lines = """
    # fish completion for bluebox (made by `bluebox completions fish`)

    complete -c bluebox -f
    complete -c bluebox -n "not __fish_seen_subcommand_from \(names)" -a "\(names)"

    # set APP KEY VALUE ...: keys and values by turns after the program.
    function __bluebox_set_words
    \tset -l t (commandline -opc)
    \tif test (count $t) -lt 3
    \t\treturn
    \tend
    \tset -l n 0
    \tset -l skip 0
    \t# (seq, not $t[4..-1]: a range past the end counts backwards)
    \tfor i in (seq 4 (count $t))
    \t\tif test $skip = 1
    \t\t\tset skip 0
    \t\telse if test "$t[$i]" = --library
    \t\t\tset skip 1
    \t\telse
    \t\t\tset n (math $n + 1)
    \t\tend
    \tend
    \tif test (math $n % 2) = 0
    \t\tprintf '%s\\n' \(settingSpecs(linux: linux).map(\.name).joined(separator: " "))
    \t\treturn
    \tend
    \tswitch $t[-1]

    """
    for s in settingSpecs(linux: linux) where !s.values.isEmpty {
        lines += "\tcase \(s.name)\n\t\tprintf '%s\\n' \(s.values.joined(separator: " "))\n"
    }
    lines += "\tend\nend\n\n"
    for c in specs {
        let on = "-n \"__fish_seen_subcommand_from \(c.name)\""
        for o in c.options {
            let long = String(o.name.dropFirst(2))
            switch o.arg {
            case .none: lines += "complete -c bluebox \(on) -l \(long)\n"
            case .file, .snapshot: lines += "complete -c bluebox \(on) -l \(long) -r -F\n"
            case .folder: lines += "complete -c bluebox \(on) -l \(long) -r -a \"(__fish_complete_directories)\"\n"
            case .program: lines += "complete -c bluebox \(on) -l \(long) -r -F -a \"(bluebox complete-words programs 2>/dev/null)\"\n"
            case .theme: lines += "complete -c bluebox \(on) -l \(long) -r -F -a \"(bluebox complete-words themes 2>/dev/null)\"\n"
            case .words(let w): lines += "complete -c bluebox \(on) -l \(long) -x -a \"\(w.joined(separator: " "))\"\n"
            case .text: lines += "complete -c bluebox \(on) -l \(long) -x\n"
            }
        }
        if !c.words.isEmpty {
            lines += "complete -c bluebox -n \"__fish_seen_subcommand_from \(c.name); and not __fish_seen_subcommand_from \(c.words.joined(separator: " "))\" -a \"\(c.words.joined(separator: " "))\"\n"
        }
        if c.name == "set" {
            lines += "complete -c bluebox \(on) -a \"(__bluebox_set_words)\"\n"
        }
        switch c.operands {
        case .program where c.name == "set":
            // Only the program: the settings come after it.
            lines += "complete -c bluebox -n \"__fish_seen_subcommand_from set; and test (count (commandline -opc)) -eq 2\" "
                + "-F -a \"(bluebox complete-words programs 2>/dev/null)\"\n"
        case .program:
            lines += "complete -c bluebox \(on) -F -a \"(bluebox complete-words programs 2>/dev/null)\"\n"
        case .file, .snapshot, .theme: lines += "complete -c bluebox \(on) -F\n"
        case .folder: lines += "complete -c bluebox \(on) -a \"(__fish_complete_directories)\"\n"
        default: break
        }
    }
    return lines
}
