import CCore
#if canImport(Darwin)
import Darwin
#endif
import Foundation
import Testing

extension BlueBox {
    /// The host's clock every part of Blue Box times itself by (bbclock.c):
    /// the counter's ticks turned into nanoseconds exactly, never going back,
    /// at the rate of the host's CLOCK_MONOTONIC, and cheaper to read.
    @Suite struct HostClock {
        /// ticks·numer/denom rounded down, by 128-bit arithmetic.
        static func reference(_ ticks: UInt64, _ numer: UInt32, _ denom: UInt32) -> UInt64 {
            if numer == denom || denom == 0 { return ticks }
            let p = ticks.multipliedFullWidth(by: UInt64(numer))
            return UInt64(denom).dividingFullWidth((p.high, p.low)).quotient
        }

        @Test func ticksAsNanosecondsExactly() {
            // Apple silicon's 24 MHz counter, an Intel Mac's 1:1, and others
            // a host might report.
            let rates: [(UInt32, UInt32)] = [(125, 3), (1, 1), (3, 125), (83, 2), (1_000_000_000, 24_000_000), (7, 1)]
            var g = SystemRandomNumberGenerator()
            for (n, d) in rates {
                // Up to centuries of ticks at the counter's rate.
                let most = UInt64.max / UInt64(max(n, 1)) / 2
                var values: [UInt64] = [0, 1, 2, UInt64(d) - 1, UInt64(d), UInt64(d) + 1, 24_000_000, most]
                for _ in 0..<2000 { values.append(UInt64.random(in: 0...most, using: &g)) }
                for t in values {
                    #expect(bb_clock_ticks_ns(t, n, d) == Self.reference(t, n, d), "\(t) at \(n)/\(d)")
                }
            }
        }

        @Test func neverGoesBack() {
            var last = bb_clock_ns()
            for _ in 0..<200_000 {
                let t = bb_clock_ns()
                #expect(t >= last)
                if t < last { break }
                last = t
            }
        }

        /// It keeps the host's monotonic clock's rate: over a wait both move
        /// on by the same, within a millisecond.
        @Test func keepsTheMonotonicClocksRate() {
            let a0 = bb_clock_ns(), m0 = clock_gettime_nsec_np(CLOCK_MONOTONIC)
            usleep(50000)
            let a1 = bb_clock_ns(), m1 = clock_gettime_nsec_np(CLOCK_MONOTONIC)
            let mine = Int64(a1 - a0), theirs = Int64(m1 - m0)
            #expect(mine >= 50_000_000)
            #expect(abs(mine - theirs) < 1_000_000, "\(mine) ns against \(theirs)")
        }

        /// What a read costs, beside clock_gettime's (only reported: the
        /// machine may be busy with other work).
        @Test func readingCost() {
            let n = 1_000_000
            var sink: UInt64 = 0
            let t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
            for _ in 0..<n { sink &+= bb_clock_ns() }
            let t1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
            var ts = timespec()
            for _ in 0..<n {
                clock_gettime(CLOCK_MONOTONIC, &ts)
                sink &+= UInt64(ts.tv_nsec)
            }
            let t2 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)
            let mine = Double(t1 - t0) / Double(n), theirs = Double(t2 - t1) / Double(n)
            print(String(format: "host clock: %.1f ns a read, clock_gettime(CLOCK_MONOTONIC) %.1f ns", mine, theirs))
            #expect(sink != 0)
            #expect(mine < 2000)
        }
    }
}
