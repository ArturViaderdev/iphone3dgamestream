import AVFoundation
import MediaPlayer
import UIKit

/// Botones de volumen del iPhone → volumen del juego.
///
/// Con las gafas por USB-C, iOS suele tratar la salida como de volumen fijo: los botones cambian el
/// volumen del sistema pero las gafas suenan igual. Aquí se escucha ese volumen del sistema (y la
/// notificación que iOS manda al pulsar los botones) y, si el audio va por USB, se aplica al juego.
final class VolumeButtons: NSObject {
    static let shared = VolumeButtons()

    private var observation: NSKeyValueObservation?
    private let hiddenVolumeView = MPVolumeView(frame: CGRect(x: -2000, y: -2000, width: 10, height: 10))

    /// ¿El audio sale por USB (las gafas)?
    var routeIsUSB: Bool {
        AVAudioSession.sharedInstance().currentRoute.outputs.contains { $0.portType == .usbAudio }
    }

    var outputName: String {
        AVAudioSession.sharedInstance().currentRoute.outputs.first?.portName ?? "?"
    }

    func start(in window: UIWindow?) {
        // MPVolumeView en la jerarquía: iOS sigue informando del volumen aunque la salida sea fija
        if let window, hiddenVolumeView.superview == nil {
            hiddenVolumeView.alpha = 0.01
            window.addSubview(hiddenVolumeView)
        }
        let session = AVAudioSession.sharedInstance()
        observation = session.observe(\.outputVolume, options: [.new]) { [weak self] _, change in
            guard let v = change.newValue else { return }
            DispatchQueue.main.async { self?.systemVolumeChanged(v) }
        }
        // notificación interna de los botones (la mandan aunque el volumen del sistema no cambie)
        for name in ["SystemVolumeDidChange", "AVSystemController_SystemVolumeDidChangeNotification"] {
            NotificationCenter.default.addObserver(self, selector: #selector(systemNotification(_:)),
                                                   name: Notification.Name(name), object: nil)
        }
        NotificationCenter.default.addObserver(self, selector: #selector(routeChanged),
                                               name: AVAudioSession.routeChangeNotification, object: nil)
        UIApplication.shared.beginReceivingRemoteControlEvents()
        routeChanged()
    }

    /// Último volumen del sistema visto: los botones mueven el volumen de la app lo mismo que el del sistema
    /// (relativo), así se puede pasar del 100 % y no se pierde la amplificación al tocarlos.
    private var lastSystem: Float = AVAudioSession.sharedInstance().outputVolume
    private let step: Float = 1.0 / 16   // un toque de botón

    private var lastChange = Date.distantPast   // el cambio y su notificación llegan los dos: no contarlo dos veces

    private func systemVolumeChanged(_ v: Float) {
        defer { lastSystem = v }
        guard routeIsUSB else { return }
        let delta = v - lastSystem
        guard abs(delta) > 0.001 else { return }
        lastChange = Date()
        GameStream.shared.volume += delta
    }

    @objc private func systemNotification(_ n: Notification) {
        let info = n.userInfo ?? [:]
        let v = (info["Volume"] as? NSNumber) ?? (info["AVSystemController_AudioVolumeNotificationParameter"] as? NSNumber)
        guard let value = v?.floatValue else { return }
        if let reason = info["Reason"] as? String ?? info["AVSystemController_AudioVolumeChangeReasonNotificationParameter"] as? String,
           reason != "ExplicitVolumeChange" { return }
        DispatchQueue.main.async {
            // el sistema ya está al tope (o a cero) y se vuelve a pulsar: iOS no cambia su volumen,
            // pero el de la app sí (por encima del 100 % o hacia abajo)
            if abs(value - self.lastSystem) < 0.001 && self.routeIsUSB {
                if Date().timeIntervalSince(self.lastChange) < 0.3 { return }   // ya contado por el otro aviso
                if value >= 0.999 { GameStream.shared.volume += self.step }
                else if value <= 0.001 { GameStream.shared.volume -= self.step }
                return
            }
            self.systemVolumeChanged(value)
        }
    }

    @objc private func routeChanged() {
        DispatchQueue.main.async {
            // con las gafas, el volumen del sistema pasa al juego; fuera de ellas (altavoz, auriculares…)
            // los botones ya funcionan solos y aquí no se toca nada
            self.lastSystem = AVAudioSession.sharedInstance().outputVolume   // se conserva el volumen de la app
            NotificationCenter.default.post(name: GameStream.changed, object: nil)
        }
    }
}
