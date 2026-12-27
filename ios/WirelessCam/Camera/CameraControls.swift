import AVFoundation
import Foundation

extension CameraHardware {
    /// Applying a beauty slider must never cause an autofocus or exposure reset.
    func applyControls(_ s: Settings, previous old: Settings?) throws {
        let zoom = old?.zoom != s.zoom
        let torch = old?.torch != s.torch
        let focus = old?.focusMode != s.focusMode || old?.focusDistance != s.focusDistance
        let exposure = old?.exposureMode != s.exposureMode || old?.shutterNs != s.shutterNs ||
                       old?.iso != s.iso || old?.evIndex != s.evIndex || old?.aeLock != s.aeLock
        let wb = old?.wbMode != s.wbMode || old?.wbKelvin != s.wbKelvin || old?.awbLock != s.awbLock
        if zoom || torch || focus || exposure || wb {
            try device.lockForConfiguration()
            defer { device.unlockForConfiguration() }
            if torch && device.hasTorch {
                if s.torch {
                    guard device.isTorchAvailable, device.isTorchModeSupported(.on) else {
                        throw CameraFault("torch", "补光灯暂不可用，请检查设备温度")
                    }
                    device.torchMode = .on
                } else if device.torchMode != .off && device.isTorchModeSupported(.off) {
                    device.torchMode = .off
                }
            }
            if zoom {
                device.videoZoomFactor = clamp(CGFloat(s.zoom), device.minAvailableVideoZoomFactor,
                                             device.maxAvailableVideoZoomFactor)
            }
            if focus { applyFocus(s) }
            if exposure { applyExposure(s) }
            if wb { applyWhiteBalance(s) }
        }
        if old?.stabilization != s.stabilization, let link = video.connection(with: .video),
           link.isVideoStabilizationSupported {
            let active = s.stabilization && device.activeFormat.isVideoStabilizationModeSupported(.standard)
            link.preferredVideoStabilizationMode = active ? .standard : .off
        }
    }

    private func applyFocus(_ s: Settings) {
        if s.focusMode == "manual", device.isLockingFocusWithCustomLensPositionSupported {
            device.setFocusModeLocked(lensPosition: Float(s.focusDistance), completionHandler: nil)
        } else if s.focusMode == "auto", device.isFocusModeSupported(.autoFocus) {
            device.focusMode = .autoFocus
        } else if device.isFocusModeSupported(.continuousAutoFocus) {
            let center = CGPoint(x: 0.5, y: 0.5)
            if device.isFocusPointOfInterestSupported { device.focusPointOfInterest = center }
            if device.isExposurePointOfInterestSupported { device.exposurePointOfInterest = center }
            device.focusMode = .continuousAutoFocus
        }
    }

    private func applyExposure(_ s: Settings) {
        if s.exposureMode == "manual", device.isExposureModeSupported(.custom) {
            let t = CMTime(value: s.shutterNs, timescale: 1_000_000_000)
            let f = device.activeFormat
            let shutter = CMTimeMaximum(f.minExposureDuration, CMTimeMinimum(f.maxExposureDuration, t))
            let value = clamp(Float(s.iso), f.minISO, f.maxISO)
            device.setExposureModeCustom(duration: shutter, iso: value, completionHandler: nil)
        } else if s.aeLock, device.isExposureModeSupported(.locked) {
            device.exposureMode = .locked
        } else if device.isExposureModeSupported(.continuousAutoExposure) {
            device.exposureMode = .continuousAutoExposure
            let correction = clamp(Float(s.evIndex) * 0.5, device.minExposureTargetBias, device.maxExposureTargetBias)
            device.setExposureTargetBias(correction, completionHandler: nil)
        }
    }

    private func applyWhiteBalance(_ s: Settings) {
        if s.wbMode != "auto", device.isLockingWhiteBalanceWithCustomDeviceGainsSupported {
            let presets = ["incandescent": 3000, "fluorescent": 4100, "daylight": 5500, "cloudy": 6500]
            let temperature = Float(presets[s.wbMode] ?? s.wbKelvin)
            let values = AVCaptureDevice.WhiteBalanceTemperatureAndTintValues(temperature: temperature, tint: 0)
            var gains = device.deviceWhiteBalanceGains(for: values)
            let limit = device.maxWhiteBalanceGain
            func bounded(_ n: Float) -> Float { n.isFinite ? clamp(n, 1, limit) : 1 }
            gains.redGain = bounded(gains.redGain)
            gains.greenGain = bounded(gains.greenGain)
            gains.blueGain = bounded(gains.blueGain)
            device.setWhiteBalanceModeLocked(with: gains, completionHandler: nil)
        } else if s.awbLock, device.isWhiteBalanceModeSupported(.locked) {
            device.whiteBalanceMode = .locked
        } else if device.isWhiteBalanceModeSupported(.continuousAutoWhiteBalance) {
            device.whiteBalanceMode = .continuousAutoWhiteBalance
        }
    }

    var telemetry: Message {
        let gains = device.deviceWhiteBalanceGains
        let period = device.activeVideoMinFrameDuration
        let exposure = device.exposureDuration
        return [
            "iso": Int(device.iso.rounded()),
            "exposureNs": CMTimeConvertScale(exposure, timescale: 1_000_000_000, method: .roundHalfAwayFromZero).value,
            "frameDurationNs": CMTimeConvertScale(period, timescale: 1_000_000_000, method: .roundHalfAwayFromZero).value,
            "focusDistance": device.lensPosition,
            "afState": device.isAdjustingFocus ? "scanning" : (settings.focusMode == "continuous" ? "focused" : "locked"),
            "aeState": device.isAdjustingExposure ? "searching" : (settings.aeLock ? "locked" : "converged"),
            "wbGains": [gains.redGain, gains.blueGain],
            "zoom": Double(device.videoZoomFactor), "lens": front ? "front" : "main"
        ]
    }
}
