import UIKit

/// Elige y aplica la resolución de la salida USB-C.
/// Con las Rokid Air en modo 3D aparece el modo 3840x1080 (Full SBS): lo forzamos.
enum DisplayManager {
    static let autoKey = "auto"
    private static let prefKey = "displayMode"

    static var preference: String {
        get { UserDefaults.standard.string(forKey: prefKey) ?? autoKey }
        set { UserDefaults.standard.set(newValue, forKey: prefKey) }
    }

    static func key(_ mode: UIScreenMode) -> String {
        "\(Int(mode.size.width))x\(Int(mode.size.height))"
    }

    static func label(_ mode: UIScreenMode) -> String {
        "\(Int(mode.size.width))×\(Int(mode.size.height))"
    }

    static func bestMode(for screen: UIScreen) -> UIScreenMode? {
        let modes = screen.availableModes
        if preference != autoKey, let m = modes.first(where: { key($0) == preference }) {
            return m
        }
        if let m = modes.first(where: { Int($0.size.width) == 3840 && Int($0.size.height) == 1080 }) {
            return m
        }
        // Cualquier modo ultra panorámico (32:9) que ofrezca la pantalla
        if let m = modes
            .filter({ $0.size.height > 0 && $0.size.width / $0.size.height > 3.0 })
            .max(by: { $0.size.width < $1.size.width }) {
            return m
        }
        return screen.preferredMode
    }

    static func apply(to screen: UIScreen) {
        screen.overscanCompensation = .none
        guard let mode = bestMode(for: screen) else { return }
        if screen.currentMode != mode {
            screen.currentMode = mode
        }
    }

    /// Resolución real en píxeles de la salida
    static func pixelSize(of screen: UIScreen) -> CGSize {
        screen.currentMode?.size ?? CGSize(width: screen.bounds.width * screen.scale,
                                           height: screen.bounds.height * screen.scale)
    }

    /// Las gafas están en modo 3D cuando la salida es 32:9
    static func is3D(_ screen: UIScreen) -> Bool {
        let s = pixelSize(of: screen)
        return s.height > 0 && s.width / s.height > 2.5
    }
}

final class ExternalSceneDelegate: UIResponder, UIWindowSceneDelegate {
    var window: UIWindow?
    private var modeObserver: NSObjectProtocol?

    func scene(_ scene: UIScene, willConnectTo session: UISceneSession,
               options connectionOptions: UIScene.ConnectionOptions) {
        guard let windowScene = scene as? UIWindowScene else { return }
        let screen = windowScene.screen
        DisplayManager.apply(to: screen)

        let window = UIWindow(windowScene: windowScene)
        window.backgroundColor = .black
        let glasses = ExternalViewController()
        window.rootViewController = glasses
        window.isHidden = false
        glasses.start(on: screen)
        self.window = window

        modeObserver = NotificationCenter.default.addObserver(
            forName: UIScreen.modeDidChangeNotification, object: screen, queue: .main
        ) { [weak self] _ in
            self?.window?.frame = screen.bounds
            self?.window?.rootViewController?.view.setNeedsLayout()
            GameStream.shared.externalScreenChanged()
        }

        GameStream.shared.externalConnected(screen: screen)
    }

    func sceneDidDisconnect(_ scene: UIScene) {
        if let modeObserver { NotificationCenter.default.removeObserver(modeObserver) }
        (window?.rootViewController as? ExternalViewController)?.stop()
        window = nil
        GameStream.shared.externalDisconnected()
    }
}

/// Lo que se ve en las gafas: el render Metal y, sin imagen del juego, un aviso (uno por ojo en 3D)
final class ExternalViewController: UIViewController {
    private let picture = GlassesView(frame: .zero)
    private let hintLeft = UILabel()
    private let hintRight = UILabel()

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .black
        picture.frame = view.bounds
        picture.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        view.addSubview(picture)

        for label in [hintLeft, hintRight] {
            label.text = "Elige tu PC en el iPhone"
            label.textColor = UIColor(white: 0.8, alpha: 1)
            label.font = .systemFont(ofSize: 34, weight: .semibold)
            label.textAlignment = .center
            view.addSubview(label)
        }
        NotificationCenter.default.addObserver(self, selector: #selector(update),
                                               name: GameStream.changed, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(update),
                                               name: GameStream.screenChanged, object: nil)
        update()
    }

    func start(on screen: UIScreen) { picture.start(on: screen) }
    func stop() { picture.stop() }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        picture.setNeedsLayout()   // la resolución de salida puede haber cambiado
        let b = view.bounds
        let stereo = b.height > 0 && b.width / b.height > 2.5
        if stereo {
            hintLeft.frame = CGRect(x: 0, y: 0, width: b.width / 2, height: b.height)
            hintRight.frame = CGRect(x: b.width / 2, y: 0, width: b.width / 2, height: b.height)
        } else {
            hintLeft.frame = b
        }
        hintRight.isHidden = hintLeft.isHidden || !stereo
    }

    @objc private func update() {
        let p = GameStream.shared
        let text: String?
        if !p.isActive {
            text = "Elige tu PC en el iPhone"
        } else if !p.isStreaming {
            text = p.message
        } else {
            text = nil
        }
        hintLeft.text = text
        hintRight.text = text
        hintLeft.isHidden = text == nil
        view.setNeedsLayout()
    }
}
