// Video input: the host's camera for QuickTime's camera digitizer, through
// an AVCaptureSession of its own that runs while a program takes frames
// from that digitizer.  Only a run whose user asked for the camera (the
// camera setting, or --camera) installs this, and only with a window:
// headless runs and the tests digitize the test pattern and never touch
// the camera.  macOS asks the user the first time; until they allow it (or
// if they don't) the digitizer shows black.

#if canImport(AVFoundation)
@preconcurrency import AVFoundation
import Toolbox

public final class ClassicVideoInput: NSObject, AVCaptureVideoDataOutputSampleBufferDelegate, @unchecked Sendable {
    public static let shared = ClassicVideoInput()

    private let queue = DispatchQueue(label: "bluebox.videoinput")
    /* Touched only on `queue`. */
    private var session: AVCaptureSession?
    private var wanted = false

    /// Give the machine the camera.
    public func install() {
        machine_set_video_input_handler({ start, _ in
            ClassicVideoInput.shared.capture(start)
        }, nil)
    }

    /// Start or stop capturing; false when there is no camera to use.
    private func capture(_ on: Bool) -> Bool {
        guard on else {
            queue.async { self.wanted = false; self.stop() }
            return true
        }
        guard AVCaptureDevice.default(for: .video) != nil else { return false }
        switch AVCaptureDevice.authorizationStatus(for: .video) {
        case .denied, .restricted:
            return false
        case .notDetermined:
            queue.async { self.wanted = true }
            AVCaptureDevice.requestAccess(for: .video) { granted in
                guard granted else { return }
                self.queue.async { self.start() }
            }
        default:
            queue.async { self.wanted = true; self.start() }
        }
        return true
    }

    /// On `queue`: a session from the default camera to 32-bit BGRA frames.
    private func start() {
        guard wanted, session == nil, let device = AVCaptureDevice.default(for: .video),
              let input = try? AVCaptureDeviceInput(device: device) else { return }
        let session = AVCaptureSession()
        session.beginConfiguration()
        if session.canSetSessionPreset(.vga640x480) { session.sessionPreset = .vga640x480 }
        guard session.canAddInput(input) else { return }
        session.addInput(input)
        let output = AVCaptureVideoDataOutput()
        output.videoSettings = [kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA]
        output.alwaysDiscardsLateVideoFrames = true
        output.setSampleBufferDelegate(self, queue: queue)
        guard session.canAddOutput(output) else { return }
        session.addOutput(output)
        session.commitConfiguration()
        session.startRunning()
        self.session = session
    }

    private func stop() {
        guard let session else { return }
        session.stopRunning()
        self.session = nil
    }

    public func captureOutput(_ output: AVCaptureOutput, didOutput sampleBuffer: CMSampleBuffer,
                              from connection: AVCaptureConnection) {
        guard let pixels = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }
        CVPixelBufferLockBaseAddress(pixels, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(pixels, .readOnly) }
        guard let base = CVPixelBufferGetBaseAddress(pixels) else { return }
        machine_video_input(base.assumingMemoryBound(to: UInt8.self), Int32(CVPixelBufferGetWidth(pixels)),
                            Int32(CVPixelBufferGetHeight(pixels)), Int32(CVPixelBufferGetBytesPerRow(pixels)))
    }
}
#endif
