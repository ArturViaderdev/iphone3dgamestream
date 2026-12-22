import AVFoundation
import CoreVideo
import UIKit

/// Un PC con iphone3dstreamd (la respuesta a "status")
struct GamePC: Codable, Equatable {
    var name: String
    var port: Int
    var game: String
    var gamepad: Bool
    var error: String
    var ip: String = ""

    private enum CodingKeys: String, CodingKey { case name, port, game, gamepad, error }

    static func parse(_ json: String, ip: String) -> GamePC? {
        guard var pc = try? JSONDecoder().decode(GamePC.self, from: Data(json.utf8)) else { return nil }
        pc.ip = ip
        return pc
    }

    /// "ForzaHorizon4.exe (3D)" → "ForzaHorizon4"
    var gameTitle: String {
        game.replacingOccurrences(of: " (3D)", with: "").replacingOccurrences(of: ".exe", with: "", options: .caseInsensitive)
    }
}

/// Directo o grabación con gamestream (proyecto gamecapture), a la vez que se juega aquí
struct GamestreamStatus: Codable, Equatable {
    var ok: Bool
    var live: Bool
    var text: String
}

/// Salida de audio: AVAudioEngine que pide muestras al núcleo
final class AudioOutput {
    private let engine = AVAudioEngine()
    private var node: AVAudioSourceNode!
    private let chunk = 2048
    private let scratch = UnsafeMutablePointer<Float>.allocate(capacity: 2048 * 2)

    init(core: OpaquePointer) {
        let format = AVAudioFormat(standardFormatWithSampleRate: 48000, channels: 2)!
        node = AVAudioSourceNode(format: format) { [unowned self] _, _, frameCount, abl -> OSStatus in
            let list = UnsafeMutableAudioBufferListPointer(abl)
            guard list.count >= 2,
                  let left = list[0].mData?.assumingMemoryBound(to: Float.self),
                  let right = list[1].mData?.assumingMemoryBound(to: Float.self) else { return noErr }
            let g = self.gain
            var offset = 0
            while offset < Int(frameCount) {
                let n = min(Int(frameCount) - offset, self.chunk)
                i3_read_audio(core, self.scratch, Int32(n))
                for i in 0..<n {
                    left[offset + i] = Self.boost(self.scratch[2 * i], g)
                    right[offset + i] = Self.boost(self.scratch[2 * i + 1], g)
                }
                offset += n
            }
            return noErr
        }
        engine.attach(node)
        engine.connect(node, to: engine.mainMixerNode, format: format)
        // Al enchufar o quitar las gafas cambia la salida y el motor se para: se vuelve a arrancar
        NotificationCenter.default.addObserver(forName: .AVAudioEngineConfigurationChange, object: engine,
                                               queue: .main) { [weak self] _ in
            guard let self, self.wanted else { return }
            self.start()
        }
    }

    private var gain: Float = 1
    private var wanted = false

    /// Volumen de la app (0..2): hasta 1 en el mezclador, por encima amplificando las muestras
    func setVolume(_ v: Float) {
        engine.mainMixerNode.outputVolume = min(v, 1)
        gain = max(v, 1)
    }

    /// Amplifica sin saturar: lineal hasta 0,8 y luego se acerca suavemente a 1
    @inline(__always) private static func boost(_ x: Float, _ g: Float) -> Float {
        if g <= 1.001 { return x }
        let y = x * g
        let a = abs(y)
        if a <= 0.8 { return y }
        let c = 0.8 + 0.2 * tanhf((a - 0.8) / 0.2)
        return y < 0 ? -c : c
    }

    func start() {
        wanted = true
        if !engine.isRunning {
            try? AVAudioSession.sharedInstance().setActive(true)
            try? engine.start()
        }
    }

    func stop() {
        wanted = false
        engine.stop()
    }
}

/// La partida en marcha: une el núcleo (red y descodificación), el sonido y las pantallas
final class GameStream {
    static let shared = GameStream()
    static let changed = Notification.Name("I3StreamChanged")
    static let screenChanged = Notification.Name("I3ScreenChanged")
    static let port = Int32(I3_PORT)

    let core: OpaquePointer
    private let audio: AudioOutput
    /// Parar espera a los hilos de red: siempre aquí, nunca en el hilo de la pantalla
    private let work = DispatchQueue(label: "partida", qos: .userInitiated)
    private var timer: Timer?
    private var suspended = false

    private(set) var pc: GamePC?
    private(set) var stats = I3Stats()
    private(set) var message = ""
    private(set) var gamestream: GamestreamStatus?
    private(set) weak var externalScreen: UIScreen?

    /// Fotograma en pantalla. Lo renueva sólo una vista por refresco: las gafas o, sin ellas, la vista previa
    /// (la dibuja el hilo de las gafas y la lee el de la interfaz)
    var currentFrame: CVPixelBuffer? {
        frameLock.lock()
        defer { frameLock.unlock() }
        return frame
    }
    private var frame: CVPixelBuffer?
    private let frameLock = NSLock()
    private func setFrame(_ f: CVPixelBuffer?) {
        frameLock.lock()
        frame = f
        frameLock.unlock()
    }

    private let defaults = UserDefaults.standard

    private init() {
        core = i3_create()
        audio = AudioOutput(core: core)
        audio.setVolume(volume)
        i3_set_smooth(core, smooth ? 1 : 0)
    }

    // MARK: - Ajustes

    /// Mb/s; 0 = automática (la que diga el PC, 60 por defecto)
    static let bitrates = [0, 30, 45, 60, 80, 100, 120, 150]
    var bitrate: Int {
        get { defaults.integer(forKey: "bitrate") }
        set {
            defaults.set(newValue, forKey: "bitrate")
            if pc != nil { connect() }
            post()
        }
    }
    var smooth: Bool {
        get { defaults.object(forKey: "fluid") as? Bool ?? true }
        set { defaults.set(newValue, forKey: "fluid"); i3_set_smooth(core, newValue ? 1 : 0); post() }
    }
    var swapEyes: Bool {
        get { defaults.bool(forKey: "swapEyes") }
        set { defaults.set(newValue, forKey: "swapEyes"); post() }
    }
    var screenScale: Float = UserDefaults.standard.object(forKey: "screenScale") as? Float ?? 1 {
        didSet { defaults.set(screenScale, forKey: "screenScale"); post() }
    }
    /// Volumen (0..2, 1 = 100 %): la barra, o los botones del iPhone cuando el audio va a las gafas
    var volume: Float = UserDefaults.standard.object(forKey: "volume") as? Float ?? 1 {
        didSet {
            volume = min(max(volume, 0), VolumeControl.maxVolume)
            defaults.set(volume, forKey: "volume")
            audio.setVolume(volume)
            post()
        }
    }

    // MARK: - Jugar

    var isActive: Bool { pc != nil }
    var isStreaming: Bool { Int(stats.state) == Int(I3S_STREAMING) }
    var isStopped: Bool { Int(stats.state) == Int(I3S_STOPPED) }

    func play(_ newPC: GamePC) {
        pc = newPC
        gamestream = nil
        defaults.set(newPC.ip, forKey: "lastPC")
        audio.start()
        connect()
        timer?.invalidate()
        timer = Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in self?.tick() }
    }

    /// (Re)conecta con los ajustes de ahora
    func connect() {
        guard let pc else { return }
        let core = self.core, kbps = Int32(bitrate * 1000)
        stats = I3Stats()
        stats.state = Int32(I3S_CONNECTING)
        message = "Conectando…"
        starting += 1
        work.async {
            i3_start(core, pc.ip, Int32(pc.port), kbps)
            DispatchQueue.main.async { self.starting -= 1 }
        }
        post()
    }

    func quit() {
        timer?.invalidate()
        timer = nil
        pc = nil
        gamestream = nil
        audio.stop()
        let core = self.core
        work.async {
            i3_remove_pad(core)   // la partida puede seguir en el PC, con su propio mando
            i3_stop(core)
            self.setFrame(nil)
        }
        post()
    }

    func suspend() {
        guard isActive else { return }
        suspended = true
        audio.stop()
        let core = self.core
        work.async { i3_stop(core) }
    }

    func resume() {
        guard suspended else { return }
        suspended = false
        guard isActive else { return }
        audio.start()
        connect()
    }

    private var ticks = 0
    private var starting = 0           // conexiones pedidas que aún no han empezado
    private func tick() {
        guard isActive, !suspended, starting == 0 else { return }
        var s = I3Stats()
        i3_stats(core, &s)
        stats = s
        var buf = [CChar](repeating: 0, count: 256)
        i3_message(core, &buf, 256)
        message = String(cString: buf)
        if !isStreaming { setFrame(nil) }
        ticks += 1
        if ticks % 5 == 1 { refreshGamestream() }
        post()
    }

    /// Una vez por refresco, desde la vista que manda
    func advance() {
        if let raw = i3_next_frame(core) {
            setFrame(Unmanaged<CVPixelBuffer>.fromOpaque(raw).takeRetainedValue())
        }
    }

    /// Ajuste del 3D en el juego (los mismos que Ctrl+Mayús+F3… en el teclado del PC)
    func key(_ k: I3Key, hold: Int32 = 150) { i3_send_key(core, Int32(k.rawValue), hold) }

    // MARK: - Directo / grabación

    private let askQueue = DispatchQueue(label: "gamestream", qos: .utility)

    private func refreshGamestream() {
        askGamestream("status") { _ in }
        guard let pc else { return }
        askQueue.async {   // qué juego hay abierto ahora
            guard let json = GameStream.request(pc.ip, Int32(pc.port), "status", timeout: 2000),
                  let now = GamePC.parse(json, ip: pc.ip) else { return }
            DispatchQueue.main.async { if self.pc?.ip == now.ip { self.pc = now } }
        }
    }

    func askGamestream(_ order: String, done: @escaping (GamestreamStatus) -> Void) {
        guard let pc else { return }
        askQueue.async {
            let json = GameStream.request(pc.ip, Int32(pc.port), "gamestream " + order, timeout: 20000) ?? ""
            let st = (try? JSONDecoder().decode(GamestreamStatus.self, from: Data(json.utf8)))
                ?? GamestreamStatus(ok: false, live: false, text: "El PC no contesta")
            DispatchQueue.main.async {
                guard self.pc?.ip == pc.ip else { return }
                self.gamestream = st
                done(st)
                self.post()
            }
        }
    }

    // MARK: - Buscar PCs (bloquean: llamar fuera del hilo principal)

    static func request(_ host: String, _ port: Int32, _ cmd: String, timeout: Int32) -> String? {
        var buf = [CChar](repeating: 0, count: 2048)
        return i3_request(host, port, cmd, timeout, &buf, 2048) != 0 ? String(cString: buf) : nil
    }

    static func discover() -> [GamePC] {
        var buf = [CChar](repeating: 0, count: 16384)
        _ = i3_discover(port, 1200, &buf, 16384)
        return String(cString: buf).split(separator: "\n").compactMap { line in
            let p = line.split(separator: " ", maxSplits: 1)
            return p.count == 2 ? GamePC.parse(String(p[1]), ip: String(p[0])) : nil
        }
    }

    // MARK: - Pantalla externa

    func externalConnected(screen: UIScreen) {
        externalScreen = screen
        NotificationCenter.default.post(name: Self.screenChanged, object: nil)
    }
    func externalScreenChanged() { NotificationCenter.default.post(name: Self.screenChanged, object: nil) }
    func externalDisconnected() {
        externalScreen = nil
        NotificationCenter.default.post(name: Self.screenChanged, object: nil)
    }

    private func post() { NotificationCenter.default.post(name: Self.changed, object: nil) }
}
