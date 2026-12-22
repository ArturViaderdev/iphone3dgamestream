import AVFoundation
import UIKit

@main
final class AppDelegate: UIResponder, UIApplicationDelegate {

    func application(_ application: UIApplication,
                     didFinishLaunchingWithOptions launchOptions: [UIApplication.LaunchOptionsKey: Any]?) -> Bool {
        // Sonido aunque el interruptor de silencio esté activado, con el búfer más corto que dé el iPhone
        let session = AVAudioSession.sharedInstance()
        try? session.setCategory(.playback, mode: .default)
        try? session.setPreferredSampleRate(48000)
        try? session.setPreferredIOBufferDuration(0.005)
        try? session.setActive(true)
        Gamepad.shared.start()
        return true
    }

    // Escena del móvil (interactiva) y escena de la pantalla externa (gafas)
    func application(_ application: UIApplication,
                     configurationForConnecting connectingSceneSession: UISceneSession,
                     options: UIScene.ConnectionOptions) -> UISceneConfiguration {
        if connectingSceneSession.role == .windowExternalDisplayNonInteractive {
            let config = UISceneConfiguration(name: "External", sessionRole: connectingSceneSession.role)
            config.delegateClass = ExternalSceneDelegate.self
            return config
        }
        let config = UISceneConfiguration(name: "Phone", sessionRole: connectingSceneSession.role)
        config.delegateClass = PhoneSceneDelegate.self
        return config
    }
}

final class PhoneSceneDelegate: UIResponder, UIWindowSceneDelegate {
    var window: UIWindow?

    func scene(_ scene: UIScene, willConnectTo session: UISceneSession,
               options connectionOptions: UIScene.ConnectionOptions) {
        guard let windowScene = scene as? UIWindowScene else { return }
        let window = UIWindow(windowScene: windowScene)
        let nav = UINavigationController(rootViewController: ConnectViewController())
        nav.navigationBar.prefersLargeTitles = true
        window.rootViewController = nav
        window.overrideUserInterfaceStyle = .dark
        window.makeKeyAndVisible()
        self.window = window
        VolumeButtons.shared.start(in: window)
    }

    func sceneDidBecomeActive(_ scene: UIScene) {
        // Si el iPhone se bloquea, iOS apaga la salida USB-C: evitamos el autobloqueo
        UIApplication.shared.isIdleTimerDisabled = true
    }

    func sceneWillResignActive(_ scene: UIScene) {
        UIApplication.shared.isIdleTimerDisabled = false
    }

    // En segundo plano iOS corta la red y el descodificador: se suelta el PC y se retoma al volver
    func sceneDidEnterBackground(_ scene: UIScene) { GameStream.shared.suspend() }
    func sceneWillEnterForeground(_ scene: UIScene) { GameStream.shared.resume() }
}
