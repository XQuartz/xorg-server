// ax-windows: inspect and drive the accessibility (AX) windows of XQuartz from outside the process.
//
// Run:   swift ax-windows.swift <command> [--pid N]
// Build: swiftc -O -o ax-windows ax-windows.swift
//
// The terminal that runs the tool needs the Accessibility permission (System Settings > Privacy & Security >
// Accessibility). meson does not build this file.
//
// Commands:
//   list                 one line per element of AXWindows, then the CGWindowList entries of the process
//   watch                print the AX notifications of the application and its windows
//   raise N | main N | focus N | minimize N | restore N | close N
//   move N X Y | resize N W H
//                        act on window N (the index that `list` prints), then read it back after 0, 100 and 500 ms
//   hit X Y              the element at a screen point (top-left origin), and its window
//   stress S             call `list` in a loop for S seconds and report the slowest call (> 250 ms fails)

import AppKit
import ApplicationServices

@_silgen_name("_AXUIElementGetWindow")
func _AXUIElementGetWindow(_ element: AXUIElement, _ windowID: UnsafeMutablePointer<CGWindowID>) -> AXError

func fail(_ message: String) -> Never {
    FileHandle.standardError.write((message + "\n").data(using: .utf8)!)
    exit(1)
}

func attribute(_ element: AXUIElement, _ name: String) -> AnyObject? {
    var value: AnyObject?
    let error = AXUIElementCopyAttributeValue(element, name as CFString, &value)
    return error == .success ? value : nil
}

func string(_ element: AXUIElement, _ name: String) -> String {
    return attribute(element, name) as? String ?? "-"
}

func bool(_ element: AXUIElement, _ name: String) -> String {
    guard let value = attribute(element, name) as? Bool else { return "-" }
    return value ? "1" : "0"
}

func point(_ element: AXUIElement, _ name: String) -> CGPoint? {
    guard let value = attribute(element, name), CFGetTypeID(value) == AXValueGetTypeID() else { return nil }
    var p = CGPoint.zero
    return AXValueGetValue(value as! AXValue, .cgPoint, &p) ? p : nil
}

func size(_ element: AXUIElement, _ name: String) -> CGSize? {
    guard let value = attribute(element, name), CFGetTypeID(value) == AXValueGetTypeID() else { return nil }
    var s = CGSize.zero
    return AXValueGetValue(value as! AXValue, .cgSize, &s) ? s : nil
}

func settable(_ element: AXUIElement, _ name: String) -> String {
    var result = DarwinBoolean(false)
    guard AXUIElementIsAttributeSettable(element, name as CFString, &result) == .success else { return "-" }
    return result.boolValue ? "1" : "0"
}

func windowID(_ element: AXUIElement) -> String {
    var wid = CGWindowID(0)
    let error = _AXUIElementGetWindow(element, &wid)
    return error == .success ? String(wid) : "err\(error.rawValue)"
}

func actions(_ element: AXUIElement) -> [String] {
    var names: CFArray?
    guard AXUIElementCopyActionNames(element, &names) == .success, let list = names as? [String] else { return [] }
    return list
}

func elementPid(_ element: AXUIElement) -> pid_t {
    var pid = pid_t(0)
    AXUIElementGetPid(element, &pid)
    return pid
}

func describe(_ element: AXUIElement?) -> String {
    guard let element = element else { return "nil" }
    let role = string(element, kAXRoleAttribute)
    let title = string(element, kAXTitleAttribute)
    return "\(role) \"\(title)\" wid=\(windowID(element))"
}

func element(_ value: AnyObject?) -> AXUIElement? {
    guard let value = value, CFGetTypeID(value) == AXUIElementGetTypeID() else { return nil }
    return (value as! AXUIElement)
}

func targetPid(_ arguments: inout [String]) -> pid_t {
    if let index = arguments.firstIndex(of: "--pid"), index + 1 < arguments.count,
       let pid = pid_t(arguments[index + 1]) {
        arguments.removeSubrange(index...index + 1)
        return pid
    }
    let apps = NSRunningApplication.runningApplications(withBundleIdentifier: "org.xquartz.X11")
    if let app = apps.first(where: { $0.executableURL?.lastPathComponent == "X11.bin" }) ?? apps.first {
        return app.processIdentifier
    }
    fail("XQuartz (org.xquartz.X11) is not running. Use --pid N.")
}

func windows(_ app: AXUIElement) -> [AXUIElement] {
    return (attribute(app, kAXWindowsAttribute) as? [AXUIElement]) ?? []
}

func line(_ index: Int, _ w: AXUIElement) -> String {
    let p = point(w, kAXPositionAttribute)
    let s = size(w, kAXSizeAttribute)
    let pos = p.map { "\(Int($0.x)),\(Int($0.y))" } ?? "-"
    let sz = s.map { "\(Int($0.width))x\(Int($0.height))" } ?? "-"
    let close = element(attribute(w, kAXCloseButtonAttribute))
    let minimize = element(attribute(w, kAXMinimizeButtonAttribute))
    let buttons = [("close", close), ("min", minimize)].map { name, b -> String in
        guard let b = b else { return "\(name)=none" }
        return "\(name)=\(bool(b, kAXEnabledAttribute))/wid=\(windowID(b))"
    }.joined(separator: " ")
    return "[\(index)] \(string(w, kAXRoleAttribute))/\(string(w, kAXSubroleAttribute)) " +
        "\"\(string(w, kAXTitleAttribute))\" pos=\(pos) size=\(sz) " +
        "min=\(bool(w, kAXMinimizedAttribute)) main=\(bool(w, kAXMainAttribute)) " +
        "focused=\(bool(w, kAXFocusedAttribute)) " +
        "settable(pos=\(settable(w, kAXPositionAttribute)) size=\(settable(w, kAXSizeAttribute)) " +
        "min=\(settable(w, kAXMinimizedAttribute)) main=\(settable(w, kAXMainAttribute))) " +
        "actions=\(actions(w)) \(buttons) wid=\(windowID(w))"
}

func list(_ app: AXUIElement, pid: pid_t, quiet: Bool = false) {
    let ws = windows(app)
    var rects: [CGRect] = []
    for (index, w) in ws.enumerated() {
        if let p = point(w, kAXPositionAttribute), let s = size(w, kAXSizeAttribute) {
            rects.append(CGRect(origin: p, size: s))
        }
        if !quiet { print(line(index, w)) }
    }
    if quiet { return }
    print("-- CGWindowList entries of pid \(pid)")
    let info = CGWindowListCopyWindowInfo(.optionAll, kCGNullWindowID) as? [[String: AnyObject]] ?? []
    for entry in info where (entry[kCGWindowOwnerPID as String] as? pid_t) == pid {
        let number = entry[kCGWindowNumber as String] as? Int ?? 0
        let layer = entry[kCGWindowLayer as String] as? Int ?? 0
        let onscreen = entry[kCGWindowIsOnscreen as String] as? Bool ?? false
        let name = entry[kCGWindowName as String] as? String ?? "-"
        var bounds = CGRect.zero
        if let dict = entry[kCGWindowBounds as String] as? NSDictionary {
            bounds = CGRect(dictionaryRepresentation: dict as CFDictionary) ?? .zero
        }
        let match = rects.firstIndex(where: {
            abs($0.minX - bounds.minX) <= 1 && abs($0.minY - bounds.minY) <= 1 &&
                abs($0.width - bounds.width) <= 1 && abs($0.height - bounds.height) <= 1
        })
        print("  wid=\(number) layer=\(layer) onscreen=\(onscreen) \"\(name)\" \(bounds)" +
              (match.map { " = [\($0)]" } ?? ""))
    }
    print("AXMainWindow: \(describe(element(attribute(app, kAXMainWindowAttribute))))")
    print("AXFocusedWindow: \(describe(element(attribute(app, kAXFocusedWindowAttribute))))")
    print("AXFocusedUIElement: \(describe(element(attribute(app, kAXFocusedUIElementAttribute))))")
}

func check(_ error: AXError, _ what: String) {
    print("\(what): \(error == .success ? "ok" : "error \(error.rawValue)")")
}

func act(_ app: AXUIElement, _ command: String, _ args: [String]) {
    guard let first = args.first, let index = Int(first) else { fail("usage: \(command) N ...") }
    let ws = windows(app)
    guard index >= 0 && index < ws.count else { fail("no window \(index); there are \(ws.count)") }
    let w = ws[index]
    let numbers = args.dropFirst().compactMap { Double($0) }
    switch command {
    case "raise":
        check(AXUIElementPerformAction(w, kAXRaiseAction as CFString), "AXRaise")
    case "main":
        check(AXUIElementSetAttributeValue(w, kAXMainAttribute as CFString, kCFBooleanTrue), "AXMain=1")
    case "focus":
        check(AXUIElementSetAttributeValue(w, kAXFocusedAttribute as CFString, kCFBooleanTrue), "AXFocused=1")
    case "minimize":
        check(AXUIElementSetAttributeValue(w, kAXMinimizedAttribute as CFString, kCFBooleanTrue), "AXMinimized=1")
    case "restore":
        check(AXUIElementSetAttributeValue(w, kAXMinimizedAttribute as CFString, kCFBooleanFalse), "AXMinimized=0")
    case "close":
        guard let button = element(attribute(w, kAXCloseButtonAttribute)) else { fail("no close button") }
        check(AXUIElementPerformAction(button, kAXPressAction as CFString), "AXPress close")
    case "move":
        guard numbers.count == 2 else { fail("usage: move N X Y") }
        var p = CGPoint(x: numbers[0], y: numbers[1])
        check(AXUIElementSetAttributeValue(w, kAXPositionAttribute as CFString, AXValueCreate(.cgPoint, &p)!),
              "AXPosition=\(p)")
    case "resize":
        guard numbers.count == 2 else { fail("usage: resize N W H") }
        var s = CGSize(width: numbers[0], height: numbers[1])
        check(AXUIElementSetAttributeValue(w, kAXSizeAttribute as CFString, AXValueCreate(.cgSize, &s)!),
              "AXSize=\(s)")
    default:
        fail("unknown command \(command)")
    }
    for delay in [0, 100, 500] {
        usleep(useconds_t(delay * 1000))
        print("+\(delay)ms \(line(index, w))")
    }
}

// The system-wide answer depends on which application is in front at the point. The application answer does not.
func hit(_ app: AXUIElement, _ args: [String]) {
    let numbers = args.compactMap { Float($0) }
    guard numbers.count == 2 else { fail("usage: hit X Y") }
    for (name, target) in [("system-wide", AXUIElementCreateSystemWide()), ("application", app)] {
        var result: AXUIElement?
        let error = AXUIElementCopyElementAtPosition(target, numbers[0], numbers[1], &result)
        guard error == .success, let found = result else {
            print("\(name): error \(error.rawValue)")
            continue
        }
        print("\(name): \(describe(found)) pid=\(elementPid(found)) " +
              "window=\(describe(element(attribute(found, kAXWindowAttribute))))")
    }
}

func stress(_ app: AXUIElement, pid: pid_t, _ args: [String]) {
    guard let seconds = Double(args.first ?? "") else { fail("usage: stress S") }
    let end = Date().addingTimeInterval(seconds)
    var calls = 0
    var slowest = 0.0
    while Date() < end {
        let start = Date()
        list(app, pid: pid, quiet: true)
        slowest = max(slowest, Date().timeIntervalSince(start))
        calls += 1
    }
    print("calls=\(calls) slowest=\(Int(slowest * 1000))ms")
    exit(slowest > 0.25 ? 1 : 0)
}

final class Watcher {
    let app: AXUIElement
    var observer: AXObserver?
    var observed = Set<CFHashCode>()
    var count = 0
    var second = Int(Date().timeIntervalSince1970)

    static let appNotifications = [kAXWindowCreatedNotification, kAXMainWindowChangedNotification,
                                   kAXFocusedWindowChangedNotification, kAXFocusedUIElementChangedNotification]
    static let windowNotifications = [kAXUIElementDestroyedNotification, kAXTitleChangedNotification,
                                      kAXWindowMovedNotification, kAXWindowResizedNotification,
                                      kAXWindowMiniaturizedNotification, kAXWindowDeminiaturizedNotification]

    init(app: AXUIElement, pid: pid_t) {
        self.app = app
        let callback: AXObserverCallback = { _, element, notification, refcon in
            let watcher = Unmanaged<Watcher>.fromOpaque(refcon!).takeUnretainedValue()
            watcher.received(element, notification as String)
        }
        guard AXObserverCreate(pid, callback, &observer) == .success, let observer = observer else {
            fail("AXObserverCreate failed")
        }
        CFRunLoopAddSource(CFRunLoopGetCurrent(), AXObserverGetRunLoopSource(observer), .defaultMode)
        let refcon = Unmanaged.passUnretained(self).toOpaque()
        for name in Watcher.appNotifications {
            check(AXObserverAddNotification(observer, app, name as CFString, refcon), "observe app \(name)")
        }
        for w in windows(app) { observe(w) }
    }

    func observe(_ w: AXUIElement) {
        guard let observer = observer, !observed.contains(CFHash(w)) else { return }
        observed.insert(CFHash(w))
        let refcon = Unmanaged.passUnretained(self).toOpaque()
        for name in Watcher.windowNotifications {
            AXObserverAddNotification(observer, w, name as CFString, refcon)
        }
    }

    func received(_ element: AXUIElement, _ notification: String) {
        let now = Int(Date().timeIntervalSince1970)
        if now != second {
            if count > 0 { print("-- \(count) notifications in second \(second)") }
            second = now
            count = 0
        }
        count += 1
        let stamp = String(format: "%.3f", Date().timeIntervalSince1970)
        print("\(stamp) \(notification) \(describe(element))")
        if notification == kAXWindowCreatedNotification as String { observe(element) }
        if notification == kAXUIElementDestroyedNotification as String { observed.remove(CFHash(element)) }
    }
}

setvbuf(stdout, nil, _IOLBF, 0)
var arguments = Array(CommandLine.arguments.dropFirst())
let pid = targetPid(&arguments)
let app = AXUIElementCreateApplication(pid)

let options = [kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String: true] as CFDictionary
if !AXIsProcessTrustedWithOptions(options) {
    var value: AnyObject?
    let error = AXUIElementCopyAttributeValue(app, kAXWindowsAttribute as CFString, &value)
    print("This process has no Accessibility permission. AXWindows: error \(error.rawValue)")
    exit(1)
}

guard let command = arguments.first else { fail("usage: ax-windows list|watch|raise|...|hit|stress [--pid N]") }
let rest = Array(arguments.dropFirst())
switch command {
case "list":
    list(app, pid: pid)
case "watch":
    let watcher = Watcher(app: app, pid: pid)
    withExtendedLifetime(watcher) { CFRunLoopRun() }
case "hit":
    hit(app, rest)
case "stress":
    stress(app, pid: pid, rest)
default:
    act(app, command, rest)
}
