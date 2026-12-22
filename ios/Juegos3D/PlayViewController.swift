import MetalKit
import UIKit

/// La partida en marcha. El juego se ve en las gafas; aquí, una vista previa (ojo izquierdo) y los controles.
final class PlayViewController: UIViewController {
    private let game = GameStream.shared
    private let preview = MTKView(frame: .zero)
    private var renderer: Renderer3D?

    private let overlay = UILabel()
    private let titleLabel = UILabel()
    private let glassesLabel = UILabel()
    private let statsLabel = UILabel()
    private let volumeSlider = VolumeControl()
    private lazy var reconnect: UIButton = {
        var c = UIButton.Configuration.filled()
        c.title = "Volver a conectar"
        return UIButton(configuration: c, primaryAction: UIAction { [weak self] _ in
            Gamepad.shared.announce()
            self?.game.connect()
        })
    }()
    private lazy var liveButton: UIButton = {
        let b = UIButton(configuration: .tinted(), primaryAction: UIAction { [weak self] _ in self?.toggleLive() })
        return b
    }()
    private var liveBusy = false

    private var dimWindow: UIWindow?
    private var savedBrightness: CGFloat = 0.5

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .black
        navigationItem.largeTitleDisplayMode = .never
        overrideUserInterfaceStyle = .dark

        preview.translatesAutoresizingMaskIntoConstraints = false
        preview.layer.cornerRadius = 8
        preview.clipsToBounds = true
        renderer = Renderer3D(view: preview)
        overlay.translatesAutoresizingMaskIntoConstraints = false
        overlay.textAlignment = .center
        overlay.numberOfLines = 0
        overlay.textColor = UIColor(white: 0.8, alpha: 1)
        overlay.font = .systemFont(ofSize: 16, weight: .medium)

        titleLabel.font = .systemFont(ofSize: 17, weight: .semibold)
        titleLabel.textColor = .white
        glassesLabel.font = .systemFont(ofSize: 13, weight: .medium)
        statsLabel.font = .monospacedDigitSystemFont(ofSize: 12, weight: .regular)
        statsLabel.textColor = .secondaryLabel
        statsLabel.numberOfLines = 0

        volumeSlider.value = game.volume
        volumeSlider.onChange = { [weak self] v in self?.game.volume = v }

        // Ajuste del 3D: para no tener que ir al teclado del PC con las gafas puestas
        let depth = UIStackView(arrangedSubviews: [
            stepper("Profundidad", I3_KEY_SEP_DOWN, I3_KEY_SEP_UP, "minus", "plus"),
            stepper("Convergencia", I3_KEY_CONV_DOWN, I3_KEY_CONV_UP, "minus", "plus"),
            stepper("HUD: cerca / lejos", I3_KEY_HUD_NEAR, I3_KEY_HUD_FAR, "minus", "plus")
        ])
        depth.axis = .vertical
        depth.spacing = 6
        let toggles = UIStackView(arrangedSubviews: [
            small("Guardar") { [weak self] in self?.game.key(I3_KEY_SAVE); self?.toast("Guardado para este juego") },
            small("3D sí/no") { [weak self] in self?.game.key(I3_KEY_STEREO) },
            small("Bordes") { [weak self] in self?.game.key(I3_KEY_EDGES); self?.toast("Bordes vacíos: ocultar / mostrar") },
            small("Invertir") { [weak self] in self?.game.swapEyes.toggle() }
        ])
        toggles.distribution = .fillEqually
        toggles.spacing = 8

        let menus = UIStackView(arrangedSubviews: [
            makeMenuButton("dial.high", "Calidad") { [weak self] in self?.qualityMenu() ?? [] },
            makeMenuButton("rectangle.inset.filled", "Pantalla") { [weak self] in self?.screenMenu() ?? [] },
            makeMenuButton("gamecontroller.fill", "Mando") { [weak self] in self?.gamepadMenu() ?? [] },
            makeMenuButton("moon.fill", "Apagar móvil") { [weak self] in
                [UIAction(title: "Apagar la pantalla del móvil", image: UIImage(systemName: "moon.fill")) { _ in self?.toggleDim() }]
            }
        ])
        menus.distribution = .fillEqually

        let stack = UIStackView(arrangedSubviews: [preview, titleLabel, glassesLabel, statsLabel, reconnect, depth, toggles,
                                                   volumeSlider, liveButton, menus])
        stack.axis = .vertical
        stack.spacing = 10
        stack.setCustomSpacing(4, after: titleLabel)
        stack.setCustomSpacing(4, after: glassesLabel)
        stack.setCustomSpacing(16, after: statsLabel)
        stack.setCustomSpacing(16, after: toggles)
        stack.setCustomSpacing(20, after: volumeSlider)
        stack.translatesAutoresizingMaskIntoConstraints = false
        let scroll = UIScrollView()
        scroll.translatesAutoresizingMaskIntoConstraints = false
        scroll.delaysContentTouches = false
        view.addSubview(scroll)
        scroll.addSubview(stack)
        preview.addSubview(overlay)
        let content = scroll.contentLayoutGuide, safe = view.safeAreaLayoutGuide
        NSLayoutConstraint.activate([
            scroll.topAnchor.constraint(equalTo: safe.topAnchor),
            scroll.bottomAnchor.constraint(equalTo: safe.bottomAnchor),
            scroll.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            scroll.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            stack.topAnchor.constraint(equalTo: content.topAnchor, constant: 8),
            stack.bottomAnchor.constraint(equalTo: content.bottomAnchor, constant: -8),
            stack.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 16),
            stack.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -16),
            stack.widthAnchor.constraint(equalTo: scroll.frameLayoutGuide.widthAnchor, constant: -32),
            preview.heightAnchor.constraint(equalTo: preview.widthAnchor, multiplier: 9.0 / 16.0),
            overlay.leadingAnchor.constraint(equalTo: preview.leadingAnchor, constant: 16),
            overlay.trailingAnchor.constraint(equalTo: preview.trailingAnchor, constant: -16),
            overlay.centerYAnchor.constraint(equalTo: preview.centerYAnchor)
        ])

        for n in [GameStream.changed, GameStream.screenChanged] {
            NotificationCenter.default.addObserver(self, selector: #selector(refresh), name: n, object: nil)
        }
        refresh()
    }

    override func viewDidDisappear(_ animated: Bool) {
        super.viewDidDisappear(animated)
        preview.isPaused = true
        if isMovingFromParent { game.quit() }
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        preview.isPaused = false
    }

    // MARK: - Botones

    /// Fila con − y +. Mantener pulsado sigue moviendo el ajuste, como en el teclado
    private func stepper(_ title: String, _ minus: I3Key, _ plus: I3Key, _ minusIcon: String, _ plusIcon: String) -> UIView {
        let l = UILabel()
        l.text = title
        l.textColor = .white
        l.font = .systemFont(ofSize: 15)
        let row = UIStackView(arrangedSubviews: [l, HoldButton(minusIcon, minus), HoldButton(plusIcon, plus)])
        row.spacing = 8
        row.alignment = .center
        l.setContentHuggingPriority(.defaultLow, for: .horizontal)
        return row
    }

    private func small(_ title: String, _ action: @escaping () -> Void) -> UIButton {
        var c = UIButton.Configuration.gray()
        c.title = title
        c.buttonSize = .small
        c.titleLineBreakMode = .byTruncatingTail
        return UIButton(configuration: c, primaryAction: UIAction { _ in action() })
    }

    private func makeMenuButton(_ symbol: String, _ title: String, _ items: @escaping () -> [UIMenuElement]) -> UIButton {
        var c = UIButton.Configuration.plain()
        c.image = UIImage(systemName: symbol) ?? UIImage(systemName: "circle")
        c.title = title
        c.imagePlacement = .top
        c.imagePadding = 6
        c.preferredSymbolConfigurationForImage = UIImage.SymbolConfiguration(pointSize: 22, weight: .regular)
        c.titleTextAttributesTransformer = UIConfigurationTextAttributesTransformer { a in
            var a = a
            a.font = .systemFont(ofSize: 12, weight: .medium)
            return a
        }
        let b = UIButton(configuration: c)
        b.tintColor = .white
        b.menu = UIMenu(children: [UIDeferredMenuElement.uncached { completion in completion(items()) }])
        b.showsMenuAsPrimaryAction = true
        return b
    }

    // MARK: - Menús

    private func qualityMenu() -> [UIMenuElement] {
        [
            UIMenu(title: "Calidad máxima (no cambia la grabación)", options: .displayInline, children: QualityMenu.items()),
            UIAction(title: "Movimiento fluido", state: game.smooth ? .on : .off) { [weak self] _ in self?.game.smooth.toggle() }
        ]
    }

    private func gamepadMenu() -> [UIMenuElement] {
        let g = Gamepad.shared
        return [
            UIAction(title: "El conectado al PC", state: g.enabled ? .off : .on) { _ in g.enabled = false },
            UIAction(title: "El del iPhone, si hay" + (g.name.map { " (\($0))" } ?? ""), state: g.enabled ? .on : .off) { _ in g.enabled = true }
        ]
    }

    private func screenMenu() -> [UIMenuElement] {
        let sizes: [Float] = [1.0, 0.95, 0.9, 0.85, 0.8, 0.7, 0.6]
        let sizeItems = sizes.map { s in
            UIAction(title: s == 1 ? "Pantalla completa" : "\(Int((s * 100).rounded())) %",
                     state: abs(game.screenScale - s) < 0.01 ? .on : .off) { [weak self] _ in
                self?.game.screenScale = s
            }
        }
        var items: [UIMenuElement] = [UIMenu(title: "Tamaño de la imagen en las gafas", options: .displayInline, children: sizeItems)]
        if let screen = game.externalScreen {
            let pref = DisplayManager.preference
            var modes: [UIMenuElement] = [
                UIAction(title: "Automático (3840×1080 si existe)", state: pref == DisplayManager.autoKey ? .on : .off) { _ in
                    DisplayManager.preference = DisplayManager.autoKey
                    DisplayManager.apply(to: screen)
                }
            ]
            for m in screen.availableModes.sorted(by: { $0.size.width * $0.size.height > $1.size.width * $1.size.height }) {
                let k = DisplayManager.key(m)
                modes.append(UIAction(title: DisplayManager.label(m) + (screen.currentMode == m ? " (actual)" : ""),
                                      state: pref == k ? .on : .off) { _ in
                    DisplayManager.preference = k
                    DisplayManager.apply(to: screen)
                })
            }
            items.append(UIMenu(title: "Resolución de salida USB-C", children: modes))
        }
        return items
    }

    // MARK: - Directo / grabación

    private func toggleLive() {
        guard let g = game.gamestream, !liveBusy else { return }
        if g.live { order("stop"); return }
        let a = UIAlertController(title: "¿Empezar gamestream?",
                                  message: "El PC empezará a emitir en directo o a grabar, según los destinos de su gamestream.conf.",
                                  preferredStyle: .alert)
        a.addAction(UIAlertAction(title: "Cancelar", style: .cancel))
        a.addAction(UIAlertAction(title: "Empezar", style: .default) { [weak self] _ in self?.order("start") })
        present(a, animated: true)
    }

    private func order(_ what: String) {
        liveBusy = true
        refresh()
        game.askGamestream(what) { [weak self] st in
            self?.liveBusy = false
            if what == "start" || !st.ok { self?.toast(st.text) }
            self?.refresh()
        }
    }

    private func toast(_ text: String) {
        let l = UILabel()
        l.text = "  " + text + "  "
        l.numberOfLines = 2
        l.font = .systemFont(ofSize: 14, weight: .medium)
        l.textColor = .white
        l.textAlignment = .center
        l.backgroundColor = UIColor(white: 0.2, alpha: 0.95)
        l.layer.cornerRadius = 10
        l.clipsToBounds = true
        let w = view.bounds.width - 48
        l.frame = CGRect(x: 24, y: view.safeAreaInsets.top + 12, width: w, height: 48)
        view.addSubview(l)
        UIView.animate(withDuration: 0.4, delay: 2.5, options: [], animations: { l.alpha = 0 }, completion: { _ in l.removeFromSuperview() })
    }

    // MARK: - Pantalla del móvil apagada

    // iOS no deja apagarla sin cortar también las gafas, pero en una pantalla OLED un píxel negro está
    // apagado: se tapa todo, también la hora y la barra de abajo, y el aviso se va a los 3 segundos.
    private func toggleDim() {
        guard dimWindow == nil, let scene = view.window?.windowScene else { return }
        savedBrightness = scene.screen.brightness
        let w = UIWindow(windowScene: scene)
        w.windowLevel = .alert + 1
        w.backgroundColor = .black
        let black = BlackViewController()
        black.onTap = { [weak self] in self?.undim() }
        w.rootViewController = black
        w.makeKeyAndVisible()
        dimWindow = w
        scene.screen.brightness = 0
        // Sin gafas la vista previa es la que pide los fotogramas: sólo se para si están puestas
        preview.isPaused = game.externalScreen != nil
    }

    private func undim() {
        guard let w = dimWindow else { return }
        w.windowScene?.screen.brightness = savedBrightness
        w.isHidden = true
        dimWindow = nil
        view.window?.makeKey()
        preview.isPaused = false
    }

    // MARK: - Estado

    @objc private func refresh() {
        guard let pc = game.pc else { return }
        title = pc.name
        let withGlasses = game.externalScreen != nil
        preview.preferredFramesPerSecond = withGlasses ? 20 : 60   // con las gafas puestas, menos trabajo y menos calor
        if dimWindow != nil { preview.isPaused = withGlasses }

        titleLabel.text = pc.game.isEmpty ? "Juego del PC" : pc.gameTitle
        let g = GlassesStatus.current
        glassesLabel.text = "Gafas: " + g.text
        glassesLabel.textColor = g.color
        overlay.text = game.isStreaming ? nil : game.message
        reconnect.isHidden = !game.isStopped

        let s = game.stats
        if game.isStreaming {
            var line = String(format: "%.0f fps · %.0f Mb/s de %d", s.fps, s.mbps, Int(s.target_kbps) / 1000)
            if s.latency_ms > 0 { line += String(format: " · %.0f ms", s.latency_ms) }
            line += "\nTirones en 10 s: \(s.hitches_pc) del PC, \(s.hitches_net) de la Wi-Fi · vídeo por \(s.hardware != 0 ? "hardware" : "software")"
            line += "\nMando: " + (Gamepad.shared.inUse ? (Gamepad.shared.name ?? "iPhone") + (pc.gamepad ? "" : " (el PC no deja crear el mando virtual)") : "el del PC")
            statsLabel.text = line
        } else {
            statsLabel.text = "Abre el juego en el PC con iphone3d-run"
        }
        if !volumeSlider.isTracking { volumeSlider.value = game.volume }

        var c = UIButton.Configuration.tinted()
        c.imagePadding = 8
        c.showsActivityIndicator = liveBusy
        if let gs = game.gamestream, gs.ok {
            c.title = gs.live ? "Parar directo / grabación" : "Empezar directo / grabación"
            c.image = UIImage(systemName: gs.live ? "stop.circle.fill" : "record.circle")
            c.baseForegroundColor = .systemRed
            c.baseBackgroundColor = .systemRed
            liveButton.isEnabled = !liveBusy
        } else {
            c.title = "gamestream no está en marcha en el PC"
            liveButton.isEnabled = false
        }
        liveButton.configuration = c
    }
}

/// Botón que repite mientras se mantiene pulsado
final class HoldButton: UIButton {
    private var timer: Timer?
    private var key = I3_KEY_SEP_UP

    convenience init(_ symbol: String, _ key: I3Key) {
        self.init(type: .system)
        self.key = key
        var c = UIButton.Configuration.gray()
        c.image = UIImage(systemName: symbol)
        c.contentInsets = NSDirectionalEdgeInsets(top: 8, leading: 22, bottom: 8, trailing: 22)
        configuration = c
        addTarget(self, action: #selector(down), for: .touchDown)
        addTarget(self, action: #selector(up), for: [.touchUpInside, .touchUpOutside, .touchCancel])
    }

    @objc private func down() {
        fire()
        timer = Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { [weak self] _ in self?.fire() }
    }
    @objc private func up() {
        timer?.invalidate()
        timer = nil
    }
    private func fire() { GameStream.shared.key(key, hold: 120) }
}

/// Pantalla totalmente negra: sin hora, sin barra de inicio y sin texto pasados 3 segundos. Un toque la quita
final class BlackViewController: UIViewController {
    var onTap: (() -> Void)?
    override var prefersStatusBarHidden: Bool { true }
    override var prefersHomeIndicatorAutoHidden: Bool { true }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .black
        let l = UILabel(frame: view.bounds)
        l.text = "Toca para volver"
        l.textColor = UIColor(white: 0.4, alpha: 1)
        l.textAlignment = .center
        l.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        view.addSubview(l)
        UIView.animate(withDuration: 0.5, delay: 3, options: [], animations: { l.alpha = 0 }, completion: { _ in l.removeFromSuperview() })
        view.addGestureRecognizer(UITapGestureRecognizer(target: self, action: #selector(tap)))
    }
    @objc private func tap() { onTap?() }
}
