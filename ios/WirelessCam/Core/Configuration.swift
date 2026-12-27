import Foundation

struct CameraMode: Hashable {
    let width: Int
    let height: Int
    let fps: Int
    let codec: String
}

struct CameraProfile {
    let modes: [CameraMode]
    var picture = (width: 1920, height: 1080)
    var minISO = 32, maxISO = 3200
    var minShutter: Int64 = 100_000, maxShutter: Int64 = 33_333_333
    var minEV = -6, maxEV = 6
    var maxZoom = 1.0
    var torch = false, flash = false, stabilization = false
    var manualFocus = false, tapFocus = false, manualExposure = false, manualWB = false
    var beauty = false
    var canSwitchCamera = false, frontCamera = false

    var capabilities: Message {
        let keys = modes.enumerated().filter { pair in
            let mode = pair.element
            return !modes.prefix(pair.offset).contains {
                $0.width == mode.width && $0.height == mode.height && $0.codec == mode.codec
            }
        }.map { $0.element }
        let options: [Message] = keys.map { mode in
            let rates = modes.filter {
                $0.width == mode.width && $0.height == mode.height && $0.codec == mode.codec
            }.map(\.fps).sorted()
            return ["width": mode.width, "height": mode.height, "codec": mode.codec, "fps": rates]
        }
        return [
            "canSwitchCamera": canSwitchCamera, "frontCamera": frontCamera,
            "canPhotoDuringRecording": false, "maxVideoPhotoFps": 30,
            "videoOptions": options, "photoSizes": [["width": picture.width, "height": picture.height]],
            "isoMin": minISO, "isoMax": maxISO, "shutterMinNs": minShutter,
            "shutterMaxNs": maxShutter, "evMin": minEV, "evMax": maxEV, "evStep": 0.5,
            "minFocusDiopters": 1.0, "maxZoom": maxZoom, "wideZoom": 0, "teleZoom": 0,
            "hasFlash": flash, "hasTorch": torch, "lockFraming": true, "hasStabilization": stabilization,
            "wbPresets": manualWB ? ["incandescent", "fluorescent", "daylight", "cloudy"] : [],
            "kelvinMin": 2500, "kelvinMax": 10000, "canFlip": true, "canBeauty": beauty,
            "canFrameMode": true, "frameRatios": Settings.ratios, "zoomStep": 0.01,
            "canFaceShape": beauty, "canManualFocus": manualFocus, "focusUnit": "position",
            "canTapFocus": tapFocus, "canManualExposure": manualExposure, "canManualWB": manualWB
        ]
    }
}

struct Settings: Codable, Equatable {
    static let ratios = ["16:9", "9:16", "1:1", "4:3", "3:4"]
    var frameRatio = "native", frameMode = "auto", frameFit = "fill"
    var mode = "video"
    var videoWidth = 1920, videoHeight = 1080, fps = 30, codec = "h264", bitrate = 0
    var photoWidth = 1920, photoHeight = 1080, photoFlash = "off"
    var stabilization = false, torch = false, rotation = -1, flip = "none"
    var zoom = 1.0, focusMode = "continuous", focusDistance = 0.0
    var exposureMode = "auto", evIndex = 0, aeLock = false, iso = 400
    var shutterNs: Int64 = 16_666_667
    var wbMode = "auto", wbKelvin = 5000, awbLock = false
    var beautyEnabled = false, beautySmooth = 38, beautyBright = 20, beautyRosy = 12
    var beautySlim = 0, beautyEyes = 0, beautyNose = 0, beautyChin = 0

    var video: CameraMode { CameraMode(width: videoWidth, height: videoHeight, fps: fps, codec: codec) }
    var isPhoto: Bool { mode == "photo" }
    var active: Bool { beautyEnabled && !isPhoto }
    var track: Bool { active && (beautySlim != 0 || beautyEyes != 0 || beautyNose != 0 || beautyChin != 0) }
    var skin: Bool { active && beautySmooth + beautyBright + beautyRosy > 0 }
    var actualBitrate: Int {
        if bitrate > 0 { return bitrate }
        let base = videoWidth >= 3840 ? 50_000_000 : (videoWidth >= 1920 ? 16_000_000 : 8_000_000)
        return Int(Double(base) * (fps > 30 ? 1.5 : 1) * (codec == "hevc" ? 0.7 : 1))
    }
    var json: Message {
        guard let data = try? JSONEncoder().encode(self),
              let object = try? JSONSerialization.jsonObject(with: data) as? Message else { return [:] }
        return object
    }

    func angle(_ automatic: Int) -> Int { rotation == -1 ? automatic : rotation }

    var coded: (width: Int, height: Int) { codedSize(videoWidth, videoHeight) }
    func codedSize(_ w: Int, _ h: Int) -> (width: Int, height: Int) {
        let a, b: Int
        switch frameRatio {
        case "16:9", "9:16": (a,b) = (16,9)
        case "4:3", "3:4": (a,b) = (4,3)
        case "1:1": (a,b) = (1,1)
        default: return (w,h)
        }
        let n = min(w/a, h/b) / 2 * 2
        return (a*n,b*n)
    }

    /// An explicit fill preset may need the long edge on the sensor's short
    /// axis. Pick a larger available 16:9 input at the SAME frame rate for
    /// either pose, without changing the requested format or digital zoom.
    func captureMode(in modes: [CameraMode]) -> CameraMode {
        guard !isPhoto, frameMode != "auto", frameFit == "fill", coded.width > videoHeight else { return video }
        return modes.filter { $0.fps == fps && $0.codec == codec && $0.height >= coded.width }
            .min { $0.width < $1.width } ?? video
    }

    /// Largest integral JPEG canvas that does not enlarge a crop.
    func photoCanvas(width: Double, height: Double) -> (width: Int, height: Int) {
        let a, b: Int
        switch frameRatio {
        case "1:1": (a,b) = (1,1)
        case "4:3": (a,b) = (4,3)
        case "3:4": (a,b) = (3,4)
        default: (a,b) = frameMode == "portrait" ? (9,16) : (16,9)
        }
        let maxSide = max(width, height)
        let n = frameFit == "fit" ? maxSide / Double(max(a,b)) : min(width/Double(a), height/Double(b))
        // Cap the working set of the still-photo pipeline on older iPhones.
        let size = Int(min(n, (32_000_000 / Double(a*b)).squareRoot()).rounded(.down))
        return (a*size, b*size)
    }

    func outputAngle(_ source: Int) -> Int {
        switch frameMode {
        case "landscape": return 0
        case "portrait": return 90
        default: return source
        }
    }

    /// Relative transform in encoder coordinates. Normalize the input and output
    /// separately so that a 90-degree crop preserves square pixels.
    func projection(source: Int, inputW: Int, inputH: Int, outputW: Int, outputH: Int)
        -> (turn: Int, sx: Double, sy: Double) {
        let turn = (source - outputAngle(source) + 360) % 360
        let aspect = turn % 180 == 0 ? Double(inputW) / Double(inputH) : Double(inputH) / Double(inputW)
        let x = aspect * Double(outputH) / Double(outputW)
        if frameFit == "fit" { return (turn, min(1, x), min(1, 1/x)) }
        return (turn, max(1, x), max(1, 1/x))
    }

    /// Use the output axes for mirroring. Metal and taps see the same unrotated buffer.
    func flipAxes(rotation: Int) -> (x: Bool, y: Bool) {
        let turned = rotation == 90 || rotation == 270
        return (flip == (turned ? "vertical" : "horizontal"),
                flip == (turned ? "horizontal" : "vertical"))
    }

    func focusPoint(x: Double, y: Double, angle: Int) -> (Double, Double)? {
        let p = projection(source: angle, inputW: videoWidth, inputH: videoHeight,
                           outputW: coded.width, outputH: coded.height)
        let mirrored = flipAxes(rotation: outputAngle(angle))
        let u = (x - 0.5) * (mirrored.x ? -1 : 1) / p.sx + 0.5
        let v = (y - 0.5) * (mirrored.y ? -1 : 1) / p.sy + 0.5
        guard (0...1).contains(u), (0...1).contains(v) else { return nil }
        switch p.turn {
        case 90: return (v, 1-u)
        case 180: return (1-u, 1-v)
        case 270: return (1-v, u)
        default: return (u,v)
        }
    }

    func changing(_ partial: Message, profile: CameraProfile, busy: Bool) throws -> Settings {
        var fields = json
        for (key, value) in partial where fields[key] != nil { fields[key] = value }
        guard let data = try? Wire.encode(fields), var next = try? JSONDecoder().decode(Settings.self, from: data),
              ["video", "photo"].contains(next.mode), [-1, 0, 90, 180, 270].contains(next.rotation),
              ["auto", "landscape", "portrait"].contains(next.frameMode),
              ["fit", "fill"].contains(next.frameFit),
              next.frameRatio == "native" || Settings.ratios.contains(next.frameRatio),
              ["none", "horizontal", "vertical"].contains(next.flip),
              ["continuous", "auto", "manual"].contains(next.focusMode),
              ["auto", "manual"].contains(next.exposureMode),
              ["auto", "incandescent", "fluorescent", "daylight", "cloudy", "manual"].contains(next.wbMode),
              ["off", "on", "auto"].contains(next.photoFlash) else {
            throw CameraFault("setting", "拍摄参数有误")
        }
        if partial["frameMode"] != nil && partial["frameRatio"] == nil { next.frameRatio = "native" }
        switch next.frameRatio {
        case "16:9", "4:3", "1:1": next.frameMode = "landscape"
        case "9:16", "3:4": next.frameMode = "portrait"
        default: if partial["frameRatio"] != nil && partial["frameMode"] == nil { next.frameMode = "auto" }
        }
        if partial["rotation"] == nil && (frameRatio != next.frameRatio || frameMode != next.frameMode) {
            next.rotation = -1
        }
        if busy && (video != next.video || mode != next.mode || bitrate != next.bitrate ||
                    frameRatio != next.frameRatio || frameMode != next.frameMode || frameFit != next.frameFit ||
                    stabilization != next.stabilization || flip != next.flip || rotation != next.rotation ||
                    beautyEnabled != next.beautyEnabled) {
            throw CameraFault("busy", "请先停止录像，再切换画幅、取景、格式、方向、防抖或美颜开关")
        }
        guard profile.modes.contains(next.video) else {
            throw CameraFault("format", "当前镜头不支持此分辨率、编码或帧率")
        }
        if next.focusMode == "manual" && !profile.manualFocus {
            throw CameraFault("focus", "当前镜头不支持手动对焦")
        }
        if next.exposureMode == "manual" && !profile.manualExposure {
            throw CameraFault("exposure", "当前镜头不支持手动曝光")
        }
        if next.wbMode != "auto" && !profile.manualWB {
            throw CameraFault("whiteBalance", "当前镜头不支持手动白平衡")
        }
        next.torch = next.torch && profile.torch
        if !profile.flash { next.photoFlash = "off" }
        next.stabilization = next.stabilization && profile.stabilization
        next.photoWidth = profile.picture.width
        next.photoHeight = profile.picture.height
        next.zoom = clamp((next.zoom * 100).rounded() / 100, 1, profile.maxZoom)
        next.focusDistance = clamp(next.focusDistance, 0, 1)
        next.iso = clamp(next.iso, profile.minISO, profile.maxISO)
        next.shutterNs = clamp(next.shutterNs, profile.minShutter, min(profile.maxShutter, 1_000_000_000 / Int64(next.fps)))
        next.evIndex = clamp(next.evIndex, profile.minEV, profile.maxEV)
        next.wbKelvin = clamp(next.wbKelvin, 2500, 10000)
        next.bitrate = next.bitrate <= 0 ? 0 : clamp(next.bitrate, 500_000, 120_000_000)
        next.beautyEnabled = next.beautyEnabled && profile.beauty
        for key in [\Settings.beautySmooth, \.beautyBright, \.beautyRosy, \.beautySlim, \.beautyEyes, \.beautyNose] {
            next[keyPath: key] = clamp(next[keyPath: key], 0, 100)
        }
        next.beautyChin = clamp(next.beautyChin, -100, 100)
        return next
    }
}

func clamp<T: Comparable>(_ value: T, _ low: T, _ high: T) -> T {
    max(low, min(high, value))
}

/// The encoder grid and the displayed picture are deliberately separate.
/// Input is the active video format, never the much larger JPEG dimensions.
struct VideoGeometry {
    let width, height: Int
    let inputW, inputH: Int
    let source, output: Int
    let fit: Bool

    init(_ s: Settings, source: Int, inputW: Int, inputH: Int) {
        self.source = source
        self.inputW = inputW
        self.inputH = inputH
        output = s.outputAngle(source)
        fit = s.frameFit == "fit"
        let turned = (source - output) % 180 != 0
        let x = turned ? inputH : inputW, y = turned ? inputW : inputH
        let a, b: Int
        switch s.frameRatio {
        case "1:1": (a,b) = (1,1)
        case "4:3", "3:4": (a,b) = (4,3)
        default: (a,b) = (16,9)
        }
        let available = fit ? max(x/a,y/b) : min(x/a,y/b)
        let n = min(s.coded.width/a, available) / 2 * 2
        width = a*n
        height = b*n
    }

    var fields: Message {
        let sw = source % 180 == 0 ? inputW : inputH, sh = source % 180 == 0 ? inputH : inputW
        let w = output % 180 == 0 ? width : height, h = output % 180 == 0 ? height : width
        let x = Double(w) / Double(sw), y = Double(h) / Double(sh)
        let k = fit ? min(x,y) : max(x,y)
        func pixels(_ n: Double) -> Int { Int(n + 0.000001) }
        return ["frameInputWidth": inputW, "frameInputHeight": inputH,
                "recordWidth": w, "recordHeight": h,
                "sampleWidth": min(sw,pixels(Double(w)/k)), "sampleHeight": min(sh,pixels(Double(h)/k)),
                "imageWidth": min(w,pixels(Double(sw)*k)), "imageHeight": min(h,pixels(Double(sh)*k))]
    }
}
