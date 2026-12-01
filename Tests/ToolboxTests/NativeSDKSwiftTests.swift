import SDKTestSupport
import Testing

/// The native SDK's Swift overlay (Sources/BlueBoxSDKSwift), checked in
/// Tests/SDKSwiftTestSupport (linked, not imported: this target's Swift
/// sees Carbon's names, which the SDK's would meet).
extension BlueBox {
    @Suite struct NativeSDKSwift {
        func passes(_ result: UnsafePointer<CChar>?) -> Bool {
            if let result { Issue.record(Comment(rawValue: String(cString: result))) }
            return result == nil
        }

        /// Pascal strings (MacRoman), four-character codes, OSErr and
        /// OSStatus as throws, Rect and Point conveniences.
        @Test func valuesAndErrors() {
            #expect(passes(sdk_swift_value_checks()))
        }

        /// A ModalDialog filter and a sound callback as Swift closures.
        @Test func closuresAsProcedures() {
            NativeSDK().launch()
            #expect(passes(sdk_swift_closure_checks()))
        }

        /// A WDEF, CDEF, MDEF and LDEF as values with a closure per
        /// message; withPort, withPenState, withLockedHandle, MenuChoice and
        /// an EventRecord's character and modifiers.
        @Test func definitionsAndIdioms() {
            NativeSDK().launch()
            #expect(passes(sdk_swift_definition_checks()))
        }
    }
}
