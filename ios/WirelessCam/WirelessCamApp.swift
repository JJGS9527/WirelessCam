import SwiftUI
import UIKit

@main
struct WirelessCamApp: App {
    @StateObject private var model = CameraModel()
    @Environment(\.scenePhase) private var phase

    var body: some Scene {
        WindowGroup {
            CameraScreen(model: model)
                .onAppear { if phase == .active { model.activate() } }
                .onChange(of: phase) { value in
                    if value == .active { model.activate() }
                    if value == .background { model.background() }
                }
                .onReceive(NotificationCenter.default.publisher(for: UIDevice.orientationDidChangeNotification)) { _ in
                    model.rotate()
                }
                .onReceive(NotificationCenter.default.publisher(for: UIDevice.batteryLevelDidChangeNotification)) { _ in
                    model.power()
                }
                .onReceive(NotificationCenter.default.publisher(for: UIDevice.batteryStateDidChangeNotification)) { _ in
                    model.power()
                }
        }
    }
}
