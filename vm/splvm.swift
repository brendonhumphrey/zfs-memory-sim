// A small macOS VM for testing the patched kext, on Virtualization.framework.
//
//   splvm latest                                    print the URL of the newest
//                                                   macOS this Mac can run in a VM
//   splvm install VM Restore.ipsw [diskGB]   create it and install macOS
//   splvm run VM [--share DIR] [--mem GB]    boot it in a window
//   splvm recovery VM                        boot to recoveryOS
//
// Copy the bundle with `cp -Rc` while it's shut down to keep a snapshot.
import AppKit
import Virtualization

func die(_ s: String) -> Never {
    FileHandle.standardError.write(Data("splvm: \(s)\n".utf8))
    exit(1)
}

struct Bundle_ {
    let url: URL
    // Laid out like UTM's, for vz-kext-loader.  The first bundles kept
    // everything at the top, with other names.
    var old: Bool {
        FileManager.default.fileExists(atPath: url.appendingPathComponent("disk.img").path)
    }
    var data: URL { old ? url : url.appendingPathComponent("Data") }
    var disk: URL { data.appendingPathComponent("disk.img") }
    var aux: URL { data.appendingPathComponent(old ? "aux.img" : "AuxiliaryStorage") }
    var hw: URL { data.appendingPathComponent("hardware.bin") }
    var id: URL { data.appendingPathComponent("machine.bin") }
}

func configuration(_ b: Bundle_, _ platform: VZMacPlatformConfiguration,
                   memGB: UInt64, share: String?) throws -> VZVirtualMachineConfiguration {
    let c = VZVirtualMachineConfiguration()
    c.platform = platform
    c.bootLoader = VZMacOSBootLoader()
    c.cpuCount = min(4, VZVirtualMachineConfiguration.maximumAllowedCPUCount)
    c.memorySize = memGB << 30
    let g = VZMacGraphicsDeviceConfiguration()
    g.displays = [VZMacGraphicsDisplayConfiguration(widthInPixels: 1440, heightInPixels: 900,
                                                    pixelsPerInch: 80)]
    c.graphicsDevices = [g]
    c.storageDevices = [VZVirtioBlockDeviceConfiguration(
        attachment: try VZDiskImageStorageDeviceAttachment(url: b.disk, readOnly: false))]
    let n = VZVirtioNetworkDeviceConfiguration()
    n.attachment = VZNATNetworkDeviceAttachment()
    c.networkDevices = [n]
    c.pointingDevices = [VZMacTrackpadConfiguration(), VZUSBScreenCoordinatePointingDeviceConfiguration()]
    c.keyboards = [VZMacKeyboardConfiguration(), VZUSBKeyboardConfiguration()]
    if let share {
        // Shows up in the guest under /Volumes/My Shared Files, read-only so
        // that nothing in the guest can change the host's copy.
        let fs = VZVirtioFileSystemDeviceConfiguration(
            tag: VZVirtioFileSystemDeviceConfiguration.macOSGuestAutomountTag)
        fs.share = VZSingleDirectoryShare(directory: VZSharedDirectory(
            url: URL(fileURLWithPath: share), readOnly: true))
        c.directorySharingDevices = [fs]
    }
    try c.validate()
    return c
}

@MainActor
final class Runner: NSObject, NSApplicationDelegate, VZVirtualMachineDelegate {
    let vm: VZVirtualMachine
    let recovery: Bool
    var window: NSWindow?

    init(_ c: VZVirtualMachineConfiguration, recovery: Bool) {
        vm = VZVirtualMachine(configuration: c)
        self.recovery = recovery
        super.init()
        vm.delegate = self
    }

    func applicationDidFinishLaunching(_ n: Notification) {
        let v = VZVirtualMachineView()
        v.virtualMachine = vm
        v.capturesSystemKeys = true
        let w = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 1200, height: 750),
                         styleMask: [.titled, .miniaturizable, .resizable],
                         backing: .buffered, defer: false)
        w.title = recovery ? "SPL test VM (recovery)" : "SPL test VM"
        w.contentView = v
        w.center()
        w.makeKeyAndOrderFront(nil)
        window = w
        NSApp.activate(ignoringOtherApps: true)
        let o = VZMacOSVirtualMachineStartOptions()
        o.startUpFromMacOSRecovery = recovery
        vm.start(options: o) { e in if let e { die("can't start: \(e)") } }
    }

    nonisolated func guestDidStop(_ vm: VZVirtualMachine) {
        print("guest shut down")
        exit(0)
    }
    nonisolated func virtualMachine(_ vm: VZVirtualMachine, didStopWithError e: Error) {
        die("guest stopped: \(e)")
    }
}

@MainActor var keep: [AnyObject] = []

@MainActor
func install(_ b: Bundle_, _ ipsw: String, _ diskGB: UInt64) async throws {
    if FileManager.default.fileExists(atPath: b.url.path) { die("\(b.url.path) already exists") }
    let image = try await VZMacOSRestoreImage.image(from: URL(fileURLWithPath: ipsw))
    guard let req = image.mostFeaturefulSupportedConfiguration else {
        die("this Mac can't run that version in a VM")
    }
    try FileManager.default.createDirectory(at: b.data, withIntermediateDirectories: true)
    let p = VZMacPlatformConfiguration()
    p.hardwareModel = req.hardwareModel
    p.machineIdentifier = VZMacMachineIdentifier()
    p.auxiliaryStorage = try VZMacAuxiliaryStorage(creatingStorageAt: b.aux,
                                                   hardwareModel: req.hardwareModel)
    try p.hardwareModel.dataRepresentation.write(to: b.hw)
    try p.machineIdentifier.dataRepresentation.write(to: b.id)
    // Sparse: it takes only the space the guest has written.
    FileManager.default.createFile(atPath: b.disk.path, contents: nil)
    let h = try FileHandle(forWritingTo: b.disk)
    try h.truncate(atOffset: diskGB << 30)
    try h.close()
    let mem = max(8, req.minimumSupportedMemorySize >> 30)
    let vm = VZVirtualMachine(configuration: try configuration(b, p, memGB: mem, share: nil))
    let ins = VZMacOSInstaller(virtualMachine: vm, restoringFromImageAt: URL(fileURLWithPath: ipsw))
    keep = [vm, ins]
    let obs = ins.progress.observe(\.fractionCompleted) { pr, _ in
        print("installing: \(Int(pr.fractionCompleted * 100))%")
        fflush(stdout)
    }
    try await withCheckedThrowingContinuation { (k: CheckedContinuation<Void, Error>) in
        ins.install { r in k.resume(with: r) }
    }
    obs.invalidate()
    print("installed \(image.operatingSystemVersion.majorVersion).\(image.operatingSystemVersion.minorVersion) (\(image.buildVersion))")
    exit(0)
}

func load(_ b: Bundle_) throws -> VZMacPlatformConfiguration {
    let p = VZMacPlatformConfiguration()
    guard let hw = VZMacHardwareModel(dataRepresentation: try Data(contentsOf: b.hw)),
          let id = VZMacMachineIdentifier(dataRepresentation: try Data(contentsOf: b.id))
    else { die("damaged bundle") }
    p.hardwareModel = hw
    p.machineIdentifier = id
    p.auxiliaryStorage = VZMacAuxiliaryStorage(url: b.aux)
    return p
}

var a = Array(CommandLine.arguments.dropFirst())
func option(_ n: String) -> String? {
    guard let i = a.firstIndex(of: n) else { return nil }
    guard i + 1 < a.count else { die("\(n) needs a value") }
    let v = a[i + 1]
    a.removeSubrange(i...(i + 1))
    return v
}
let share = option("--share")
let memArg = option("--mem")
guard let mem = UInt64(memArg ?? "8"), (4...64).contains(mem) else { die("--mem takes 4 to 64") }
if a.first == "latest" {
    VZMacOSRestoreImage.fetchLatestSupported { r in
        switch r {
        case .success(let i):
            print(i.url.absoluteString)
            exit(0)
        case .failure(let e):
            die("can't look up the newest macOS: \(e)")
        }
    }
    dispatchMain()
}
guard a.count >= 2 else { die("usage: splvm latest, or splvm install|run|recovery VM ...") }
let b = Bundle_(url: URL(fileURLWithPath: a[1]))

switch a[0] {
case "install":
    guard a.count >= 3 else { die("install needs a restore image") }
    let gb = a.count > 3 ? UInt64(a[3]) : 80
    guard let gb, gb >= 40 else { die("the disk needs at least 40 GB") }
    Task { @MainActor in
        do { try await install(b, a[2], gb) } catch { die("\(error)") }
    }
    dispatchMain()
case "run", "recovery":
    do {
        let c = try configuration(b, try load(b), memGB: mem, share: share)
        let recovery = a[0] == "recovery"
        MainActor.assumeIsolated {
            let app = NSApplication.shared
            app.setActivationPolicy(.regular)
            let r = Runner(c, recovery: recovery)
            keep = [r]
            app.delegate = r
            app.run()
        }
    } catch { die("\(error)") }
default:
    die("unknown command \(a[0])")
}
