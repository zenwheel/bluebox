#if canImport(Accelerate) // the host framework it checks against or builds its data with
import Accelerate
import CCore
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// Mac OS 9's vecLib, called as a PowerPC program calls it (integers
    /// and pointers in r3 on, floats in f1 on taking GPR slots, vectors in
    /// v2 on), on Accelerate and on Blue Box's own C, held to the host's
    /// Accelerate (or, where Accelerate here has no sound answer, to the
    /// definition).
    @Suite(.serialized) struct VecLib {
        // MARK: Calling

        @discardableResult
        func call(_ name: String, _ args: [UInt32] = [], fp: [Float] = [], vec: [[UInt8]] = []) -> UInt32 {
            let block = tb_NewPtr(4096, true, true), stack = block + 3072
            withUnsafeMutableBytes(of: &g_ppc.gpr) { $0.storeBytes(of: stack, toByteOffset: 4, as: UInt32.self) }
            for (i, a) in args.enumerated() {
                if i < 8 {
                    withUnsafeMutableBytes(of: &g_ppc.gpr) { $0.storeBytes(of: a, toByteOffset: (3 + i) * 4, as: UInt32.self) }
                } else {
                    wr32(stack + 24 + UInt32(4 * i), a)
                }
            }
            for (i, f) in fp.enumerated() { ppc_set_fpr(&g_ppc, Int32(1 + i), Double(f)) }
            for (i, v) in vec.enumerated() {
                withUnsafeMutableBytes(of: &g_ppc.vr) { raw in
                    for (k, b) in v.enumerated() { raw[(2 + i) * 16 + k] = b }
                }
            }
            guard let fn = cfm_export_fn(name) else {
                Issue.record("\(name) is not exported")
                return 0
            }
            fn(&g_ppc)
            tb_DisposePtr(block)
            return g_ppc.gpr.3
        }

        func f1() -> Float { Float(ppc_fpr(&g_ppc, 1)) }
        func v2() -> [UInt8] { withUnsafeBytes(of: &g_ppc.vr) { Array($0[32..<48]) } }

        func put(_ xs: [Float]) -> UInt32 {
            let p = tb_NewPtr(Int32(4 * xs.count + 16), false, true)
            for (i, x) in xs.enumerated() { wr32(p + UInt32(4 * i), x.bitPattern) }
            return p
        }

        func get(_ p: UInt32, _ n: Int, stride: Int = 1) -> [Float] {
            (0..<n).map { Float(bitPattern: rd32(p + UInt32(4 * $0 * stride))) }
        }

        func split(_ re: [Float], _ im: [Float]) -> UInt32 {
            let z = tb_NewPtr(8, false, true)
            wr32(z, put(re))
            wr32(z + 4, put(im))
            return z
        }

        func parts(_ z: UInt32, _ n: Int) -> ([Float], [Float]) { (get(rd32(z), n), get(rd32(z + 4), n)) }

        /// Both paths, the host's Accelerate first.
        func bothPaths(_ body: (Bool) -> Void) {
            for host in [true, false] {
                veclib_host = host
                body(host)
            }
            veclib_host = true
        }

        func close(_ a: [Float], _ b: [Float], _ tol: Float = 1e-4, _ what: String = "") {
            #expect(a.count == b.count)
            let scale = max(1, b.map { abs($0) }.max() ?? 1)
            for (i, (x, y)) in zip(a, b).enumerated() where !(abs(x - y) <= tol * scale) {
                Issue.record("\(what)[\(i)]: \(x) vs \(y)")
                return
            }
        }

        func random(_ n: Int, seed: UInt64) -> [Float] {
            var s = seed
            return (0..<n).map { _ in
                s = s &* 6364136223846793005 &+ 1442695040888963407
                return Float(Int64(bitPattern: s >> 11) % 2000) / 100 - 10
            }
        }

        // MARK: Accelerate on host arrays

        func hostFFT(_ re: [Float], _ im: [Float], log2n: Int, dir: Int32, real: Bool) -> ([Float], [Float]) {
            var r = re, i = im
            let setup = vDSP_create_fftsetup(vDSP_Length(log2n), FFTRadix(kFFTRadix2))!
            r.withUnsafeMutableBufferPointer { rp in
                i.withUnsafeMutableBufferPointer { ip in
                    var z = DSPSplitComplex(realp: rp.baseAddress!, imagp: ip.baseAddress!)
                    if real {
                        vDSP_fft_zrip(setup, &z, 1, vDSP_Length(log2n), FFTDirection(dir))
                    } else {
                        vDSP_fft_zip(setup, &z, 1, vDSP_Length(log2n), FFTDirection(dir))
                    }
                }
            }
            vDSP_destroy_fftsetup(setup)
            return (r, i)
        }

        // MARK: FFTs

        @Test func complexAndRealFFTsMatchAccelerate() {
            bootMachine()
            let setup = call("create_fftsetup", [12, 0])
            #expect(setup != 0)
            for log2n in [1, 2, 5, 10] {
                let n = 1 << log2n
                let re = random(n, seed: UInt64(log2n)), im = random(n, seed: UInt64(log2n + 50))
                for dir: Int32 in [1, -1] {
                    let want = hostFFT(re, im, log2n: log2n, dir: dir, real: false)
                    bothPaths { host in
                        let z = split(re, im)
                        call("fft_zip", [setup, z, 1, UInt32(log2n), UInt32(bitPattern: dir)])
                        let got = parts(z, n)
                        close(got.0, want.0, 1e-5, "zip \(n) \(dir) host \(host) re")
                        close(got.1, want.1, 1e-5, "zip \(n) \(dir) host \(host) im")
                    }
                }
                // Real: n reals split even/odd into n/2.
                let h = n / 2
                let rr = Array(re[0..<h]), ri = Array(im[0..<h])
                for dir: Int32 in [1, -1] {
                    let want = hostFFT(rr, ri, log2n: log2n, dir: dir, real: true)
                    bothPaths { host in
                        let z = split(rr, ri)
                        call("fft_zrip", [setup, z, 1, UInt32(log2n), UInt32(bitPattern: dir)])
                        let got = parts(z, h)
                        close(got.0, want.0, 1e-5, "zrip \(n) \(dir) host \(host) re")
                        close(got.1, want.1, 1e-5, "zrip \(n) \(dir) host \(host) im")
                    }
                }
            }
            // Out of place, strided: every other float of the input, every
            // third of the result; the temporary buffer form the same.
            let n = 64
            let re = random(2 * n, seed: 7), im = random(2 * n, seed: 8)
            let want = hostFFT(stride(from: 0, to: 2 * n, by: 2).map { re[$0] }, stride(from: 0, to: 2 * n, by: 2).map { im[$0] },
                               log2n: 6, dir: 1, real: false)
            bothPaths { host in
                let src = split(re, im), dst = split([Float](repeating: 0, count: 3 * n), [Float](repeating: 0, count: 3 * n))
                call("fft_zopt", [setup, src, 2, dst, 3, split([0], [0]), 6, 1])
                close(get(rd32(dst), n, stride: 3), want.0, 1e-5, "zopt host \(host)")
                close(get(rd32(dst + 4), n, stride: 3), want.1, 1e-5, "zopt host \(host)")
            }
            call("destroy_fftsetup", [setup])
        }

        /// The 2D FFTs against the 2D DFT written out: complex unscaled; real
        /// doubled, packed by rows then down the two real columns.
        @Test func twoDimensionalFFTsAreTheDFT() {
            bootMachine()
            let setup = call("create_fftsetup", [8, 0])
            let rows = 8, cols = 16 // reals per row for the real one
            let x = random(rows * cols, seed: 99)
            func dft(_ u: Int, _ v: Int, _ c: Int, _ value: (Int, Int) -> (Double, Double)) -> (Double, Double) {
                var a = 0.0, b = 0.0
                for r in 0..<rows {
                    for k in 0..<c {
                        let t = -2 * Double.pi * (Double(u * r) / Double(rows) + Double(v * k) / Double(c))
                        let (xr, xi) = value(r, k)
                        a += xr * cos(t) - xi * sin(t)
                        b += xr * sin(t) + xi * cos(t)
                    }
                }
                return (a, b)
            }
            // Complex: rows by 8 complex.
            let cc = 8
            let cre = Array(x[0..<(rows * cc)]), cim = Array(x[(rows * cc)..<(2 * rows * cc)])
            var wr = [Float](), wi = [Float]()
            for u in 0..<rows {
                for v in 0..<cc {
                    let (a, b) = dft(u, v, cc) { (Double(cre[$0 * cc + $1]), Double(cim[$0 * cc + $1])) }
                    wr.append(Float(a))
                    wi.append(Float(b))
                }
            }
            bothPaths { host in
                let z = split(cre, cim)
                call("fft2d_zip", [setup, z, 1, 0, 3, 3, 1])
                let got = parts(z, rows * cc)
                close(got.0, wr, 1e-5, "fft2d_zip host \(host)")
                close(got.1, wi, 1e-5, "fft2d_zip host \(host)")
                call("fft2d_zip", [setup, z, 1, 0, 3, 3, UInt32(bitPattern: -1)])
                let back = parts(z, rows * cc)
                close(back.0, cre.map { $0 * Float(rows * cc) }, 1e-5, "fft2d_zip round trip")
            }
            // Real: rows by 16 reals, split into rows by 8.
            let h = cols / 2
            var xr = [Float](), xi = [Float]()
            for r in 0..<rows {
                for k in 0..<h {
                    xr.append(x[r * cols + 2 * k])
                    xi.append(x[r * cols + 2 * k + 1])
                }
            }
            func X(_ u: Int, _ v: Int) -> (Float, Float) {
                let (a, b) = dft(u, v, cols) { (Double(x[$0 * cols + $1]), 0) }
                return (Float(2 * a), Float(2 * b))
            }
            var er = [Float](repeating: 0, count: rows * h), ei = er
            for u in 0..<rows {
                for v in 1..<h {
                    (er[u * h + v], ei[u * h + v]) = X(u, v)
                }
            }
            // Column 0's real parts: the DC column packed down the rows;
            // its imaginary parts: the Nyquist column.
            for (col, v) in [(0, 0), (1, h)] {
                var packed = [Float](repeating: 0, count: rows)
                packed[0] = X(0, v).0
                packed[1] = X(rows / 2, v).0
                for k in 1..<(rows / 2) {
                    packed[2 * k] = X(k, v).0
                    packed[2 * k + 1] = X(k, v).1
                }
                for r in 0..<rows {
                    if col == 0 { er[r * h] = packed[r] } else { ei[r * h] = packed[r] }
                }
            }
            bothPaths { host in
                let z = split(xr, xi)
                call("fft2d_zrip", [setup, z, 1, 0, 4, 3, 1])
                let got = parts(z, rows * h)
                close(got.0, er, 1e-5, "fft2d_zrip host \(host) re")
                close(got.1, ei, 1e-5, "fft2d_zrip host \(host) im")
                call("fft2d_zrip", [setup, z, 1, 0, 4, 3, UInt32(bitPattern: -1)])
                let back = parts(z, rows * h)
                close(back.0, xr.map { $0 * Float(2 * rows * cols) }, 1e-5, "fft2d_zrip round trip")
                close(back.1, xi.map { $0 * Float(2 * rows * cols) }, 1e-5, "fft2d_zrip round trip")
            }
        }

        // MARK: vDSP's arithmetic

        @Test func vectorArithmeticMatchesAccelerate() {
            bootMachine()
            let n = 37
            let a = random(n, seed: 1), b = random(n, seed: 2), m = random(n, seed: 3)
            var want = [Float](repeating: 0, count: n)
            bothPaths { host in
                let r = put(want)
                vDSP_vadd(a, 1, b, 1, &want, 1, vDSP_Length(n))
                call("vadd", [put(a), 1, put(b), 1, r, 1, UInt32(n)])
                close(get(r, n), want, 1e-6, "vadd \(host)")
                vDSP_vsub(a, 1, b, 1, &want, 1, vDSP_Length(n))
                call("vsub", [put(a), 1, put(b), 1, r, 1, UInt32(n)])
                close(get(r, n), want, 1e-6, "vsub \(host)")
                vDSP_vmul(a, 1, b, 1, &want, 1, vDSP_Length(n))
                call("vmul", [put(a), 1, put(b), 1, r, 1, UInt32(n)])
                close(get(r, n), want, 1e-6, "vmul \(host)")
                var k: Float = 2.5
                vDSP_vsmul(a, 1, &k, &want, 1, vDSP_Length(n))
                call("vsmul", [put(a), 1, put([k]), r, 1, UInt32(n)])
                close(get(r, n), want, 1e-6, "vsmul \(host)")
                vDSP_vsq(a, 1, &want, 1, vDSP_Length(n))
                call("vsq", [put(a), 1, r, 1, UInt32(n)])
                close(get(r, n), want, 1e-6, "vsq \(host)")
                vDSP_vssq(a, 1, &want, 1, vDSP_Length(n))
                call("vssq", [put(a), 1, r, 1, UInt32(n)])
                close(get(r, n), want, 1e-6, "vssq \(host)")
                vDSP_vam(a, 1, b, 1, m, 1, &want, 1, vDSP_Length(n))
                call("vam", [put(a), 1, put(b), 1, put(m), 1, r, 1, UInt32(n)])
                close(get(r, n), want, 1e-6, "vam \(host)")
                var dot: Float = 0
                vDSP_dotpr(a, 1, b, 1, &dot, vDSP_Length(n))
                let d = put([0])
                call("dotpr", [put(a), 1, put(b), 1, d, UInt32(n)])
                close(get(d, 1), [dot], 1e-5, "dotpr \(host)")
                // A convolution with the filter run backwards (a negative
                // stride from its last element), and a strided signal.
                let nf = 5, nr = 20
                let f = Array(b[0..<nf])
                var conv = [Float](repeating: 0, count: nr)
                let sig = Array(a[0..<(nr + nf - 1)])
                f.withUnsafeBufferPointer { fp in
                    vDSP_conv(sig, 1, fp.baseAddress! + nf - 1, -1, &conv, 1, vDSP_Length(nr), vDSP_Length(nf))
                }
                let gf = put(f)
                call("conv", [put(sig), 1, gf + UInt32(4 * (nf - 1)), UInt32(bitPattern: -1), r, 1, UInt32(nr), UInt32(nf)])
                close(get(r, nr), conv, 1e-5, "conv \(host)")
            }
        }

        @Test func complexArithmeticMatchesAccelerate() {
            bootMachine()
            let n = 21
            let ar = random(n, seed: 11), ai = random(n, seed: 12), br = random(n, seed: 13), bi = random(n, seed: 14)
            let cr = random(n, seed: 15), ci = random(n, seed: 16)
            func host(_ body: (inout DSPSplitComplex, inout DSPSplitComplex, inout DSPSplitComplex, inout DSPSplitComplex) -> Void)
                -> ([Float], [Float])
            {
                var a1 = ar, a2 = ai, b1 = br, b2 = bi, c1 = cr, c2 = ci
                var o1 = [Float](repeating: 0, count: n), o2 = o1
                a1.withUnsafeMutableBufferPointer { p1 in a2.withUnsafeMutableBufferPointer { p2 in
                    b1.withUnsafeMutableBufferPointer { q1 in b2.withUnsafeMutableBufferPointer { q2 in
                        c1.withUnsafeMutableBufferPointer { s1 in c2.withUnsafeMutableBufferPointer { s2 in
                            o1.withUnsafeMutableBufferPointer { t1 in o2.withUnsafeMutableBufferPointer { t2 in
                                var A = DSPSplitComplex(realp: p1.baseAddress!, imagp: p2.baseAddress!)
                                var B = DSPSplitComplex(realp: q1.baseAddress!, imagp: q2.baseAddress!)
                                var C = DSPSplitComplex(realp: s1.baseAddress!, imagp: s2.baseAddress!)
                                var O = DSPSplitComplex(realp: t1.baseAddress!, imagp: t2.baseAddress!)
                                body(&A, &B, &C, &O)
                            } }
                        } }
                    } }
                } }
                return (o1, o2)
            }
            let N = vDSP_Length(n)
            let cases: [(String, [UInt32], ([Float], [Float]), Int)] = [
                ("zvadd", [], host { vDSP_zvadd(&$0, 1, &$1, 1, &$3, 1, N) }, n),
                ("zvsub", [], host { vDSP_zvsub(&$0, 1, &$1, 1, &$3, 1, N) }, n),
                ("zvmul", [1], host { vDSP_zvmul(&$0, 1, &$1, 1, &$3, 1, N, 1) }, n),
                ("zvmul", [UInt32(bitPattern: -1)], host { vDSP_zvmul(&$0, 1, &$1, 1, &$3, 1, N, -1) }, n),
            ]
            bothPaths { onHost in
                for (name, extra, want, count) in cases {
                    let o = split([Float](repeating: 0, count: n), [Float](repeating: 0, count: n))
                    call(name, [split(ar, ai), 1, split(br, bi), 1, o, 1, UInt32(n)] + extra)
                    let got = parts(o, count)
                    close(got.0, want.0, 1e-5, "\(name) \(extra) \(onHost)")
                    close(got.1, want.1, 1e-5, "\(name) \(extra) \(onHost)")
                }
                // zvcma: conj(A) B + C.
                let want = host { vDSP_zvcma(&$0, 1, &$1, 1, &$2, 1, &$3, 1, N) }
                let o = split([Float](repeating: 0, count: n), [Float](repeating: 0, count: n))
                call("zvcma", [split(ar, ai), 1, split(br, bi), 1, split(cr, ci), 1, o, 1, UInt32(n)])
                close(parts(o, n).0, want.0, 1e-5, "zvcma")
                close(parts(o, n).1, want.1, 1e-5, "zvcma")
                // Real operands.
                for (name, op) in [("zrvadd", 0), ("zrvsub", 1), ("zrvmul", 2)] {
                    let want = host { A, _, _, O in
                        if op == 0 { vDSP_zrvadd(&A, 1, br, 1, &O, 1, N) }
                        if op == 1 { vDSP_zrvsub(&A, 1, br, 1, &O, 1, N) }
                        if op == 2 { vDSP_zrvmul(&A, 1, br, 1, &O, 1, N) }
                    }
                    let o = split([Float](repeating: 0, count: n), [Float](repeating: 0, count: n))
                    call(name, [split(ar, ai), 1, put(br), 1, o, 1, UInt32(n)])
                    close(parts(o, n).0, want.0, 1e-5, name)
                    close(parts(o, n).1, want.1, 1e-5, name)
                }
                // Dot products: one complex result.
                for (name, conj) in [("zdotpr", false), ("zidotpr", true)] {
                    var rr: Float = 0, ri: Float = 0
                    _ = host { A, B, _, _ in
                        withUnsafeMutablePointer(to: &rr) { p in withUnsafeMutablePointer(to: &ri) { q in
                            var R = DSPSplitComplex(realp: p, imagp: q)
                            if conj { vDSP_zidotpr(&A, 1, &B, 1, &R, N) } else { vDSP_zdotpr(&A, 1, &B, 1, &R, N) }
                        } }
                    }
                    let o = split([0], [0])
                    call(name, [split(ar, ai), 1, split(br, bi), 1, o, UInt32(n)])
                    close([parts(o, 1).0[0], parts(o, 1).1[0]], [rr, ri], 1e-5, name)
                }
                var rr: Float = 0, ri: Float = 0
                _ = host { A, _, _, _ in
                    withUnsafeMutablePointer(to: &rr) { p in withUnsafeMutablePointer(to: &ri) { q in
                        var R = DSPSplitComplex(realp: p, imagp: q)
                        vDSP_zrdotpr(&A, 1, br, 1, &R, N)
                    } }
                }
                let o2 = split([0], [0])
                call("zrdotpr", [split(ar, ai), 1, put(br), 1, o2, UInt32(n)])
                close([parts(o2, 1).0[0], parts(o2, 1).1[0]], [rr, ri], 1e-5, "zrdotpr")
            }
        }

        @Test func interleavedAndSplitConvertBothWays() {
            bootMachine()
            let c = put([1, 2, 3, 4, 5, 6, 7, 8])
            let z = split([0, 0, 0, 0], [0, 0, 0, 0])
            call("ctoz", [c, 2, z, 1, 4])
            #expect(parts(z, 4).0 == [1, 3, 5, 7] && parts(z, 4).1 == [2, 4, 6, 8])
            let back = put([Float](repeating: 0, count: 8))
            call("ztoc", [z, 1, back, 2, 4])
            #expect(get(back, 8) == [1, 2, 3, 4, 5, 6, 7, 8])
        }

        // MARK: The BLAS

        /// The BLAS by their definitions, in double (CBLAS's orders: 101
        /// row-major, 102 column-major; 111 no transpose, 112 transpose).
        func at(_ m: [Float], _ r: Int, _ c: Int, _ ld: Int, _ rowMajor: Bool) -> Double {
            Double(m[rowMajor ? r * ld + c : c * ld + r])
        }

        func refGemm(_ order: UInt32, _ ta: UInt32, _ tb: UInt32, _ m: Int, _ n: Int, _ k: Int, _ alpha: Float,
                     _ a: [Float], _ lda: Int, _ b: [Float], _ ldb: Int, _ beta: Float, _ c: inout [Float], _ ldc: Int) {
            let rm = order == 101
            for i in 0..<m {
                for j in 0..<n {
                    var s = 0.0
                    for p in 0..<k {
                        let x = ta == 111 ? at(a, i, p, lda, rm) : at(a, p, i, lda, rm)
                        let y = tb == 111 ? at(b, p, j, ldb, rm) : at(b, j, p, ldb, rm)
                        s += x * y
                    }
                    let o = rm ? i * ldc + j : j * ldc + i
                    c[o] = Float(Double(alpha) * s + Double(beta) * Double(c[o]))
                }
            }
        }

        /// A BLAS vector's element i, a negative increment from the far end.
        func el(_ n: Int, _ inc: Int, _ i: Int) -> Int { inc >= 0 ? i * inc : (i - (n - 1)) * inc }

        @Test func cblasMatchesAccelerate() {
            bootMachine()
            let (m, n, k) = (5, 7, 3)
            let a = random(m * k + 10, seed: 21), b = random(k * n + 10, seed: 22), c0 = random(m * n + 20, seed: 23)
            bothPaths { host in
                for order: UInt32 in [101, 102] {
                    for (ta, tb): (UInt32, UInt32) in [(111, 111), (112, 111), (111, 112), (112, 112)] {
                        let rm = order == 101
                        let lda = (rm ? (ta == 111 ? k : m) : (ta == 111 ? m : k)) + 1
                        let ldb = (rm ? (tb == 111 ? n : k) : (tb == 111 ? k : n)) + 2
                        let ldc = (rm ? n : m) + 1
                        let need = max(m, k) * lda
                        let aa = random(need, seed: 31), bb = random(max(k, n) * ldb, seed: 32)
                        var cc = random(max(m, n) * ldc, seed: 33)
                        let gc = put(cc)
                        refGemm(order, ta, tb, m, n, k, 1.5, aa, lda, bb, ldb, 0.5, &cc, ldc)
                        call("cblas_sgemm", [order, ta, tb, UInt32(m), UInt32(n), UInt32(k), 0,
                                             put(aa), UInt32(lda), put(bb), UInt32(ldb), 0, gc, UInt32(ldc)], fp: [1.5, 0.5])
                        close(get(gc, cc.count), cc, 1e-5, "sgemm \(order) \(ta) \(tb) host \(host)")
                    }
                    // sgemv, both transposes, a negative increment.
                    for t: UInt32 in [111, 112] {
                        let lda = (order == 101 ? n : m) + 2
                        let aa = random(max(m, n) * lda, seed: 41)
                        let lx = t == 111 ? n : m, ly = t == 111 ? m : n
                        let x = random(2 * lx, seed: 42)
                        var y = random(ly, seed: 43)
                        let gy = put(y)
                        for i in 0..<ly {
                            var s = 0.0
                            for j in 0..<lx {
                                let aij = t == 111 ? at(aa, i, j, lda, order == 101) : at(aa, j, i, lda, order == 101)
                                s += aij * Double(x[el(lx, -2, j)])
                            }
                            y[i] = Float(2 * s + 0.25 * Double(y[i]))
                        }
                        call("cblas_sgemv", [order, t, UInt32(m), UInt32(n), 0, put(aa), UInt32(lda), put(x),
                                             UInt32(bitPattern: -2), 0, gy, 1], fp: [2, 0.25])
                        close(get(gy, ly), y, 1e-5, "sgemv \(order) \(t) host \(host)")
                    }
                }
                // Level 1.
                let x = Array(a[0..<12]), y = Array(b[0..<12])
                call("cblas_sdot", [6, put(x), 2, put(y), 2])
                close([f1()], [(0..<6).reduce(0) { $0 + x[2 * $1] * y[2 * $1] }], 1e-5, "sdot")
                call("cblas_snrm2", [12, put(x), 1])
                close([f1()], [x.reduce(0) { $0 + $1 * $1 }.squareRoot()], 1e-5, "snrm2")
                call("cblas_sasum", [4, put(x), 3])
                close([f1()], [(0..<4).reduce(0) { $0 + abs(x[3 * $1]) }], 1e-5, "sasum")
                let big = x.indices.max { abs(x[$0]) < abs(x[$1]) }!
                #expect(Int(call("cblas_isamax", [12, put(x), 1])) == big)
                var yy = y
                let gy = put(y)
                for i in 0..<6 { yy[el(6, -2, i)] += -0.75 * x[2 * i] }
                call("cblas_saxpy", [6, 0, put(x), 2, gy, UInt32(bitPattern: -2)], fp: [-0.75])
                close(get(gy, 12), yy, 1e-5, "saxpy")
                var xr = x, yr = y
                let gx = put(x), gy2 = put(y)
                for i in 0..<12 { (xr[i], yr[i]) = (0.6 * x[i] + 0.8 * y[i], 0.6 * y[i] - 0.8 * x[i]) }
                call("cblas_srot", [12, gx, 1, gy2, 1], fp: [0.6, 0.8])
                close(get(gx, 12), xr, 1e-5, "srot x")
                close(get(gy2, 12), yr, 1e-5, "srot y")
                var xs = x
                let gs = put(x)
                for i in 0..<4 { xs[3 * i] *= 3 }
                call("cblas_sscal", [4, 0, gs, 3], fp: [3])
                close(get(gs, 12), xs, 1e-6, "sscal")
            }
            _ = c0
        }

        /// The fixed-size products and vectorOps, row-major, against
        /// the definitions.
        @Test func matricesAndVectorOps() {
            bootMachine()
            func mm(_ a: [Float], _ b: [Float], _ m: Int, _ k: Int, _ n: Int, ta: Bool = false, tb: Bool = false) -> [Float] {
                var c = [Float](repeating: 0, count: m * n)
                refGemm(101, ta ? 112 : 111, tb ? 112 : 111, m, n, k, 1, a, ta ? m : k, b, tb ? k : n, 0, &c, n)
                return c
            }
            bothPaths { host in
                for size in [4, 8, 16, 32] {
                    let a = random(size * size, seed: UInt64(size)), b = random(size * size, seed: UInt64(size + 1))
                    let x = random(size, seed: 5)
                    let r = put([Float](repeating: 0, count: size * size))
                    call("vMultMatMat_\(size)x\(size)", [put(a), put(b), r])
                    close(get(r, size * size), mm(a, b, size, size, size), 1e-5, "MatMat \(size) \(host)")
                    call("vMultMatVec_\(size)x\(size)", [put(a), put(x), r])
                    close(get(r, size), mm(a, x, size, size, 1), 1e-5, "MatVec \(size)")
                    call("vMultVecMat_\(size)x\(size)", [put(x), put(a), r])
                    close(get(r, size), mm(x, a, 1, size, size), 1e-5, "VecMat \(size)")
                }
                let (m, n) = (8, 12)
                let a = random(m * n, seed: 61), x = random(max(m, n), seed: 62), y = random(max(m, n), seed: 63)
                // vSgemv 'n': y = 2 A x + 0.5 y; 'T': with A's transpose.
                for (form, t) in [(UInt32(Character("n").asciiValue!), false), (UInt32(Character("T").asciiValue!), true)] {
                    let lx = t ? m : n, ly = t ? n : m
                    let ax = mm(a, Array(x[0..<lx]), t ? n : m, lx, 1, ta: t)
                    let want = (0..<ly).map { 2 * ax[$0] + 0.5 * y[$0] }
                    let gy = put(Array(y[0..<ly]))
                    call("vSgemv", [form, UInt32(m), UInt32(n), 0, put(a), put(x), 0, gy], fp: [2, 0.5])
                    close(get(gy, ly), want, 1e-5, "vSgemv \(t)")
                }
                let gy = put(Array(y[0..<m]))
                call("vSgemx", [UInt32(m), UInt32(n), 0, put(a), put(x), gy], fp: [3])
                let ax = mm(a, Array(x[0..<n]), m, n, 1)
                close(get(gy, m), (0..<m).map { y[$0] + 3 * ax[$0] }, 1e-5, "vSgemx")
                let gy2 = put(Array(y[0..<n]))
                call("vSgemtx", [UInt32(m), UInt32(n), 0, put(a), put(x), gy2], fp: [3])
                let atx = mm(a, Array(x[0..<m]), n, m, 1, ta: true)
                close(get(gy2, n), (0..<n).map { y[$0] + 3 * atx[$0] }, 1e-5, "vSgemtx")
                // vSgemul: (8 by 12) (12 by 4), and with b's transpose.
                let b = random(n * 4, seed: 64)
                let r = put([Float](repeating: 0, count: m * 4))
                call("vSgemul", [UInt32(m), UInt32(n), 4, put(a), UInt32(Character("n").asciiValue!), put(b),
                                 UInt32(Character("n").asciiValue!), r])
                close(get(r, m * 4), mm(a, b, m, n, 4), 1e-5, "vSgemul")
                call("vSgemul", [UInt32(m), UInt32(n), 4, put(a), UInt32(Character("n").asciiValue!), put(b),
                                 UInt32(Character("T").asciiValue!), r])
                close(get(r, m * 4), mm(a, b, m, n, 4, tb: true), 1e-5, "vSgemul T")
                // vSgemm: 2 A B + 0.5 C.
                let cmat = random(m * 4, seed: 65)
                call("vSgemm", [UInt32(m), UInt32(n), 4, put(a), UInt32(Character("n").asciiValue!), put(b),
                                UInt32(Character("n").asciiValue!), put(cmat), 0, 0, r], fp: [2, 0.5])
                let ab = mm(a, b, m, n, 4)
                close(get(r, m * 4), (0..<(m * 4)).map { 2 * ab[$0] + 0.5 * cmat[$0] }, 1e-5, "vSgemm")
                // Transposes, outer product, sums and the rest.
                let t = put([Float](repeating: 0, count: m * n))
                call("vSgetmo", [UInt32(m), UInt32(n), put(a), t])
                let transposed: [Float] = (0..<(m * n)).map { i in a[(i % m) * n + i / m] }
                #expect(get(t, m * n) == transposed)
                let sq = put(Array(a[0..<64]))
                call("vSgetmi", [8, sq])
                let square: [Float] = (0..<64).map { i in a[(i % 8) * 8 + i / 8] }
                #expect(get(sq, 64) == square)
                call("vSgevv", [4, 8, put(x), put(y), t])
                let outer: [Float] = (0..<32).map { i in x[i / 8] * y[i % 8] }
                #expect(get(t, 32) == outer)
                let v = put(x)
                call("vSasum", [8, v])
                let asum: Float = x[0..<8].reduce(0) { $0 + abs($1) }
                close([f1()], [asum], 1e-5, "vSasum")
                call("vSdot", [8, v, put(y)])
                let dot: Float = (0..<8).reduce(0) { $0 + x[$1] * y[$1] }
                close([f1()], [dot], 1e-5, "vSdot")
                call("vSnrm2", [8, v])
                close([f1()], [x[0..<8].reduce(0) { $0 + $1 * $1 }.squareRoot()], 1e-5, "vSnrm2")
                let probe = put([1, -5, 3, 2, 9, -1, 0, 4])
                #expect(call("vIsamax", [8, probe]) == 4 && call("vIsamin", [8, probe]) == 6)
                #expect(call("vIsmax", [8, probe]) == 4 && call("vIsmin", [8, probe]) == 1)
                let gy3 = put(Array(y[0..<8]))
                call("vSaxpy", [8, 0, v, gy3], fp: [2])
                close(get(gy3, 8), (0..<8).map { y[$0] + 2 * x[$0] }, 1e-5, "vSaxpy")
            }
        }

        // MARK: vfp

        func vecf(_ xs: [Float]) -> [UInt8] { xs.flatMap { withUnsafeBytes(of: $0.bitPattern.bigEndian) { Array($0) } } }
        func vecw(_ xs: [UInt32]) -> [UInt8] { xs.flatMap { withUnsafeBytes(of: $0.bigEndian) { Array($0) } } }
        func floats(_ v: [UInt8]) -> [Float] {
            (0..<4).map { i in Float(bitPattern: v[4 * i..<4 * i + 4].reduce(0) { $0 << 8 | UInt32($1) }) }
        }
        func words(_ v: [UInt8]) -> [UInt32] { (0..<4).map { i in v[4 * i..<4 * i + 4].reduce(0) { $0 << 8 | UInt32($1) } } }

        @Test func vectorMathMatchesAccelerate() {
            bootMachine()
            let x: [Float] = [0.3, -1.25, 2.5, 0.75], y: [Float] = [1.5, 0.5, -2, 3]
            typealias VV = (UnsafeMutablePointer<Float>, UnsafePointer<Float>, UnsafePointer<Int32>) -> Void
            let unary: [(String, VV)] = [
                ("vsinf", vvsinf), ("vcosf", vvcosf), ("vtanf", vvtanf), ("vatanf", vvatanf), ("vsinhf", vvsinhf),
                ("vcoshf", vvcoshf), ("vtanhf", vvtanhf), ("vasinhf", vvasinhf), ("vexpf", vvexpf), ("vexpm1f", vvexpm1f),
                ("vfabf", vvfabsf),
            ]
            var count: Int32 = 4
            for (name, fn) in unary {
                var want = [Float](repeating: 0, count: 4)
                fn(&want, x, &count)
                call(name, vec: [vecf(x)])
                close(floats(v2()), want, 2e-6, name)
            }
            let pos = x.map { abs($0) + 0.1 }
            for (name, fn) in [("vlogf", vvlogf), ("vsqrtf", vvsqrtf), ("vrsqrtf", vvrsqrtf), ("vlog1pf", vvlog1pf),
                               ("vacoshf", vvacoshf)] as [(String, VV)] {
                var want = [Float](repeating: 0, count: 4)
                let arg = name == "vacoshf" ? pos.map { $0 + 1 } : pos
                fn(&want, arg, &count)
                call(name, vec: [vecf(arg)])
                close(floats(v2()), want, 2e-6, name)
            }
            let unit = x.map { $0 / 4 }
            for (name, fn) in [("vasinf", vvasinf), ("vacosf", vvacosf), ("vatanhf", vvatanhf)] as [(String, VV)] {
                var want = [Float](repeating: 0, count: 4)
                fn(&want, unit, &count)
                call(name, vec: [vecf(unit)])
                close(floats(v2()), want, 2e-6, name)
            }
            typealias VV2 = (UnsafeMutablePointer<Float>, UnsafePointer<Float>, UnsafePointer<Float>, UnsafePointer<Int32>) -> Void
            // vvatan2f(z, y, x), vvpowf(z, y, x) = x^y, vvdivf(z, y, x) = y / x,
            // vvcopysignf(z, y, x): y's magnitude, x's sign.
            var want = [Float](repeating: 0, count: 4)
            vvatan2f(&want, x, y, &count)
            call("vatan2f", vec: [vecf(x), vecf(y)])
            close(floats(v2()), want, 2e-6, "vatan2f")
            vvpowf(&want, y, pos, &count)
            call("vpowf", vec: [vecf(pos), vecf(y)])
            close(floats(v2()), want, 2e-6, "vpowf")
            vvdivf(&want, x, y, &count)
            call("vdivf", vec: [vecf(x), vecf(y)])
            close(floats(v2()), want, 1e-7, "vdivf")
            vvcopysignf(&want, x, y, &count)
            call("vcopysignf", vec: [vecf(x), vecf(y)])
            close(floats(v2()), want, 0, "vcopysignf")
            vvfmodf(&want, x, y, &count)
            call("vfmodf", vec: [vecf(x), vecf(y)])
            close(floats(v2()), want, 1e-6, "vfmodf")
            vvremainderf(&want, x, y, &count)
            call("vremainderf", vec: [vecf(x), vecf(y)])
            close(floats(v2()), want, 1e-6, "vremainderf")
            vvnextafterf(&want, x, y, &count)
            call("vnextafterf", vec: [vecf(x), vecf(y)])
            close(floats(v2()), want, 0, "vnextafterf")
            // The integer-powered and the rest.
            call("vipowf", vec: [vecf([2, -3, 0.5, 10]), vecw([10, 3, UInt32(bitPattern: -2), 0])])
            #expect(floats(v2()) == [1024, -27, 4, 1])
            call("vscalbf", vec: [vecf([1, 3, -0.5, 7]), vecw([3, UInt32(bitPattern: -1), 4, 0])])
            #expect(floats(v2()) == [8, 1.5, -8, 7])
            call("vclassifyf", vec: [vecw([0x7FA0_0000, 0x7FC0_0000, 0xFF80_0000, 0x8000_0000])])
            #expect(words(v2()) == [0, 1, 2, 3]) // FP_SNAN, FP_QNAN, FP_INFINITE, FP_ZERO
            call("vclassifyf", vec: [vecw([0x3F80_0000, 0x0000_0001, 0, 0])])
            #expect(words(v2())[0...1] == [4, 5])
            call("vsignbitf", vec: [vecf([-0.0, 0, -1, 1])])
            #expect(words(v2()) == [1, 0, 1, 0])
            let q = tb_NewPtr(16, false, true)
            call("vremquof", [q], vec: [vecf([7, -7, 10, 5.5]), vecf([2, 2, 3, 1])])
            #expect(floats(v2()) == [-1, 1, 1, -0.5])
            #expect((0..<4).map { Int32(bitPattern: rd32(q + UInt32(4 * $0))) } == [4, -4, 3, 6])
            let table = tb_NewPtr(64, false, true)
            for i in 0..<16 { wr32(table + UInt32(4 * i), UInt32(100 + i)) }
            call("vtablelookup", [table], vec: [vecw([3, 0, 15, 7])])
            #expect(words(v2()) == [103, 100, 115, 107])
        }
            // MARK: vBigNum and vBasicOps

        /// A guest number's bytes (most significant first) as the host's
        /// Accelerate keeps the same number: every byte reversed.
        func host<T>(_ guest: [UInt8], as: T.Type) -> T {
            var v = guest.reversed() as [UInt8]
            return v.withUnsafeMutableBytes { $0.load(as: T.self) }
        }

        func guestBytes<T>(_ v: T) -> [UInt8] { withUnsafeBytes(of: v) { Array($0.reversed()) } }

        func randomBytes(_ n: Int, seed: UInt64) -> [UInt8] {
            var s = seed
            return (0..<n).map { _ in
                s = s &* 6364136223846793005 &+ 1442695040888963407
                return UInt8(truncatingIfNeeded: s >> 33)
            }
        }

        func putBytes(_ b: [UInt8]) -> UInt32 {
            let p = tb_NewPtr(Int32(b.count + 16), false, true)
            for (i, x) in b.enumerated() { wr8(p + UInt32(i), x) }
            return p
        }

        func getBytes(_ p: UInt32, _ n: Int) -> [UInt8] { (0..<n).map { rd8(p + UInt32($0)) } }

        @Test func bigNumbersMatchAccelerate() {
            bootMachine()
            typealias Op256 = (UnsafePointer<vU256>, UnsafePointer<vU256>, UnsafeMutablePointer<vU256>) -> Void
            typealias S256 = (UnsafePointer<vS256>, UnsafePointer<vS256>, UnsafeMutablePointer<vS256>) -> Void
            for seed in 0..<6 {
                var a = randomBytes(32, seed: UInt64(seed)), b = randomBytes(32, seed: UInt64(seed + 100))
                if seed == 1 { b = [UInt8](repeating: 0, count: 28) + [0, 0, 1, 7] } // a short divisor
                if seed == 2 { a[0] |= 0x80; b[0] |= 0x80 } // both negative
                if seed == 3 { b[0] &= 0x7F } // signs differ
                let ga = putBytes(a), gb = putBytes(b), gr = putBytes([UInt8](repeating: 0, count: 128)),
                    gq = putBytes([UInt8](repeating: 0, count: 128))
                var ha = host(a, as: vU256.self), hb = host(b, as: vU256.self), hr = vU256()
                let unsigned: [(String, Op256)] = [("vU256Add", vU256Add), ("vU256AddS", vU256AddS), ("vU256Sub", vU256Sub),
                                                   ("vU256SubS", vU256SubS), ("vU256HalfMultiply", vU256HalfMultiply)]
                for (name, fn) in unsigned {
                    fn(&ha, &hb, &hr)
                    call(name, [ga, gb, gr])
                    #expect(getBytes(gr, 32) == guestBytes(hr), "\(name) \(seed)")
                }
                var sa = host(a, as: vS256.self), sb = host(b, as: vS256.self), sr = vS256()
                let signed: [(String, S256)] = [("vS256Add", vS256Add), ("vS256AddS", vS256AddS), ("vS256Sub", vS256Sub),
                                                ("vS256SubS", vS256SubS), ("vS256HalfMultiply", vS256HalfMultiply)]
                for (name, fn) in signed {
                    fn(&sa, &sb, &sr)
                    call(name, [ga, gb, gr])
                    #expect(getBytes(gr, 32) == guestBytes(sr), "\(name) \(seed)")
                }
                var wide = vU512()
                vU256FullMultiply(&ha, &hb, &wide)
                call("vU256FullMultiply", [ga, gb, gr])
                #expect(getBytes(gr, 64) == guestBytes(wide), "vU256FullMultiply \(seed)")
                var swide = vS512()
                vS256FullMultiply(&sa, &sb, &swide)
                call("vS256FullMultiply", [ga, gb, gr])
                #expect(getBytes(gr, 64) == guestBytes(swide), "vS256FullMultiply \(seed)")
                var q = vU256(), r = vU256()
                vU256Divide(&ha, &hb, &q, &r)
                call("vU256Divide", [ga, gb, gq, gr])
                #expect(getBytes(gq, 32) == guestBytes(q) && getBytes(gr, 32) == guestBytes(r), "vU256Divide \(seed)")
                var m = vU256()
                vU256Mod(&ha, &hb, &m)
                call("vU256Mod", [ga, gb, gr])
                #expect(getBytes(gr, 32) == guestBytes(m), "vU256Mod \(seed)")
                var sq = vS256(), srem = vS256()
                vS256Divide(&sa, &sb, &sq, &srem)
                call("vS256Divide", [ga, gb, gq, gr])
                #expect(getBytes(gq, 32) == guestBytes(sq) && getBytes(gr, 32) == guestBytes(srem), "vS256Divide \(seed)")
                var n = vU256()
                vU256Neg(&ha, &n)
                call("vU256Neg", [ga, gr])
                #expect(getBytes(gr, 32) == guestBytes(n), "vU256Neg")
                for amount: UInt32 in [0, 1, 31, 32, 77, 255] {
                    typealias Sh = (UnsafePointer<vU256>, UInt32, UnsafeMutablePointer<vU256>) -> Void
                    for (name, fn) in [("vLL256Shift", vLL256Shift), ("vLR256Shift", vLR256Shift), ("vL256Rotate", vL256Rotate),
                                       ("vR256Rotate", vR256Rotate)] as [(String, Sh)] {
                        fn(&ha, amount, &hr)
                        call(name, [ga, amount, gr])
                        #expect(getBytes(gr, 32) == guestBytes(hr), "\(name) \(amount)")
                    }
                    vA256Shift(&sa, amount, &sr)
                    call("vA256Shift", [ga, amount, gr])
                    #expect(getBytes(gr, 32) == guestBytes(sr), "vA256Shift \(amount)")
                }
                // 512 and 1024 bits: the same code at other widths.
                let a2 = a + randomBytes(32, seed: 7), b2 = b + randomBytes(32, seed: 8)
                var h512a = host(a2, as: vU512.self), h512b = host(b2, as: vU512.self), q512 = vU512(), r512 = vU512()
                vU512Divide(&h512a, &h512b, &q512, &r512)
                call("vU512Divide", [putBytes(a2), putBytes(b2), gq, gr])
                #expect(getBytes(gq, 64) == guestBytes(q512) && getBytes(gr, 64) == guestBytes(r512), "vU512Divide")
                var w1024 = vU1024()
                vU512FullMultiply(&h512a, &h512b, &w1024)
                call("vU512FullMultiply", [putBytes(a2), putBytes(b2), gr])
                #expect(getBytes(gr, 128) == guestBytes(w1024), "vU512FullMultiply")
            }
        }

        @Test func vectorLanesMatchAccelerate() {
            bootMachine()
            for seed in 0..<8 {
                let a = randomBytes(16, seed: UInt64(seed + 20)), b0 = randomBytes(16, seed: UInt64(seed + 40))
                let b = b0.map { $0 == 0 ? 3 : $0 } // no zero divisors
                let rem = tb_NewPtr(16, false, true)
                func check<T>(_ name: String, _ want: T, remainder: T? = nil) {
                    call(name, [rem], vec: [a, b])
                    #expect(v2() == guestBytes(want), "\(name) \(seed)")
                    if let remainder { #expect(getBytes(rem, 16) == guestBytes(remainder), "\(name) remainder \(seed)") }
                }
                var r8 = vUInt8(), s8 = vSInt8(), r16 = vUInt16(), s16 = vSInt16(), r32 = vUInt32(), s32 = vSInt32()
                // Lanes: the host's elements run the other way, but each
                // lane's value is the guest's.
                check("vU8Divide", vU8Divide(host(a, as: vUInt8.self), host(b, as: vUInt8.self), &r8), remainder: r8)
                check("vS8Divide", vS8Divide(host(a, as: vSInt8.self), host(b, as: vSInt8.self), &s8), remainder: s8)
                check("vU16Divide", vU16Divide(host(a, as: vUInt16.self), host(b, as: vUInt16.self), &r16), remainder: r16)
                check("vS16Divide", vS16Divide(host(a, as: vSInt16.self), host(b, as: vSInt16.self), &s16), remainder: s16)
                check("vU32Divide", vU32Divide(host(a, as: vUInt32.self), host(b, as: vUInt32.self), &r32), remainder: r32)
                check("vS32Divide", vS32Divide(host(a, as: vSInt32.self), host(b, as: vSInt32.self), &s32), remainder: s32)
                check("vU64Divide", vU64Divide(host(a, as: vUInt32.self), host(b, as: vUInt32.self), &r32), remainder: r32)
                check("vS64Divide", vS64Divide(host(a, as: vSInt32.self), host(b, as: vSInt32.self), &s32), remainder: s32)
                let ua = host(a, as: vUInt32.self), ub = host(b, as: vUInt32.self)
                let sa = host(a, as: vSInt32.self), sb = host(b, as: vSInt32.self)
                check("vU8HalfMultiply", vU8HalfMultiply(host(a, as: vUInt8.self), host(b, as: vUInt8.self)))
                check("vS16HalfMultiply", vS16HalfMultiply(host(a, as: vSInt16.self), host(b, as: vSInt16.self)))
                check("vU32HalfMultiply", vU32HalfMultiply(ua, ub))
                check("vU64HalfMultiply", vU64HalfMultiply(ua, ub))
                check("vU128HalfMultiply", vU128HalfMultiply(ua, ub))
                check("vU32FullMulEven", vU32FullMulEven(ua, ub))
                check("vU32FullMulOdd", vU32FullMulOdd(ua, ub))
                check("vS32FullMulEven", vS32FullMulEven(sa, sb))
                check("vS32FullMulOdd", vS32FullMulOdd(sa, sb))
                check("vU64FullMulEven", vU64FullMulEven(ua, ub))
                check("vU64FullMulOdd", vU64FullMulOdd(ua, ub))
                check("vS64FullMulEven", vS64FullMulEven(sa, sb))
                check("vS64FullMulOdd", vS64FullMulOdd(sa, sb))
                check("vU64Add", vU64Add(ua, ub))
                check("vU64AddS", vU64AddS(ua, ub))
                check("vU64Sub", vU64Sub(ua, ub))
                check("vU64SubS", vU64SubS(ua, ub))
                check("vS64AddS", vS64AddS(sa, sb))
                check("vS64SubS", vS64SubS(sa, sb))
                check("vU128Add", vU128Add(ua, ub))
                check("vU128AddS", vU128AddS(ua, ub))
                check("vU128Sub", vU128Sub(ua, ub))
                check("vS128AddS", vS128AddS(sa, sb))
                check("vS128SubS", vS128SubS(sa, sb))
            }
            // Shifts and rotates by the factor's last byte (and with "2" the
            // last byte of each half).
            let a = randomBytes(16, seed: 5)
            for amount: UInt8 in [0, 1, 13, 32, 63] {
                var f = [UInt8](repeating: 0, count: 16)
                f[15] = amount
                f[7] = amount &+ 5
                let hv = host(a, as: vUInt32.self), hf = host(f, as: vUInt8.self)
                for (name, want) in [("vLL64Shift", vLL64Shift(hv, hf)), ("vLR64Shift", vLR64Shift(hv, hf)),
                                     ("vA64Shift", vA64Shift(hv, hf)), ("vLL64Shift2", vLL64Shift2(hv, hf)),
                                     ("vLR64Shift2", vLR64Shift2(hv, hf)), ("vA64Shift2", vA64Shift2(hv, hf)),
                                     ("vL64Rotate", vL64Rotate(hv, hf)), ("vR64Rotate", vR64Rotate(hv, hf)),
                                     ("vL64Rotate2", vL64Rotate2(hv, hf)), ("vR64Rotate2", vR64Rotate2(hv, hf)),
                                     ("vA128Shift", vA128Shift(hv, hf)), ("vL128Rotate", vL128Rotate(hv, hf)),
                                     ("vR128Rotate", vR128Rotate(hv, hf))] {
                    call(name, vec: [a, f])
                    #expect(v2() == guestBytes(want), "\(name) \(amount)")
                }
            }
        }
    }
}
#endif
