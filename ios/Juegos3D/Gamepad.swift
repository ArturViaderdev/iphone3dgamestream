import Foundation
import GameController

/// Mando conectado al iPhone por Bluetooth (Xbox, DualSense, DualShock…) → mando virtual en el PC.
/// Es opcional: sin mando en el iPhone, o con el interruptor quitado, el PC no crea ninguno y se juega
/// con el que esté conectado directamente a él.
final class Gamepad {
    static let shared = Gamepad()
    private let queue = DispatchQueue(label: "mando", qos: .userInteractive)
    private var last = I3Pad()   // (queue)

    /// Nombre del mando, para la interfaz
    private(set) var name: String?

    /// Interruptor de la app: quitado, el mando del iPhone no se manda al PC aunque esté conectado
    var enabled: Bool {
        get { UserDefaults.standard.object(forKey: "phoneGamepad") as? Bool ?? true }
        set { UserDefaults.standard.set(newValue, forKey: "phoneGamepad"); update() }
    }
    /// ¿Se está usando el del iPhone?
    var inUse: Bool { enabled && name != nil }
    private var wasInUse = false

    func start() {
        let nc = NotificationCenter.default
        nc.addObserver(forName: .GCControllerDidConnect, object: nil, queue: .main) { [weak self] _ in self?.update() }
        nc.addObserver(forName: .GCControllerDidDisconnect, object: nil, queue: .main) { [weak self] _ in self?.update() }
        update()
    }

    /// Al empezar una partida: si hay mando en el iPhone, el PC crea ya el suyo; si no, ninguno
    func announce() {
        let use = inUse
        queue.async {
            if use {
                i3_send_pad(GameStream.shared.core, &self.last)
            } else {
                self.last = I3Pad()
                i3_remove_pad(GameStream.shared.core)
            }
        }
    }

    private func update() {
        let controllers = GCController.controllers().filter { $0.extendedGamepad != nil }
        name = controllers.first?.vendorName ?? (controllers.isEmpty ? nil : "Mando")
        for c in controllers {
            c.handlerQueue = queue
            guard let pad = c.extendedGamepad else { continue }
            // Los botones Xbox / PS, Menú y Compartir van al juego, no a iOS
            for b in [pad.buttonHome, pad.buttonOptions, pad.buttonMenu] { b?.preferredSystemGestureState = enabled ? .disabled : .enabled }
            pad.valueChangedHandler = enabled ? { [weak self] pad, _ in self?.send(pad) } : nil
        }
        // Al irse (o quitar el interruptor) el PC retira el mando virtual al momento: así el mando puede
        // pasar del iPhone al PC a media partida sin quedar como jugador 2
        if inUse != wasInUse {
            wasInUse = inUse
            if GameStream.shared.isActive { announce() }
        }
        NotificationCenter.default.post(name: GameStream.changed, object: nil)
    }

    private func send(_ g: GCExtendedGamepad) {
        var b: UInt32 = 0
        func add(_ on: Bool?, _ bit: I3PadButtons) { if on == true { b |= bit.rawValue } }
        add(g.dpad.up.isPressed, I3_PAD_UP)
        add(g.dpad.down.isPressed, I3_PAD_DOWN)
        add(g.dpad.left.isPressed, I3_PAD_LEFT)
        add(g.dpad.right.isPressed, I3_PAD_RIGHT)
        add(g.buttonA.isPressed, I3_PAD_A)
        add(g.buttonB.isPressed, I3_PAD_B)
        add(g.buttonX.isPressed, I3_PAD_X)
        add(g.buttonY.isPressed, I3_PAD_Y)
        add(g.leftShoulder.isPressed, I3_PAD_LB)
        add(g.rightShoulder.isPressed, I3_PAD_RB)
        add(g.leftThumbstickButton?.isPressed, I3_PAD_L3)
        add(g.rightThumbstickButton?.isPressed, I3_PAD_R3)
        add(g.buttonMenu.isPressed, I3_PAD_START)
        add(g.buttonOptions?.isPressed, I3_PAD_BACK)
        add(g.buttonHome?.isPressed, I3_PAD_GUIDE)
        func axis(_ v: Float) -> Int16 { Int16(max(-1, min(1, v)) * 32767) }
        func trigger(_ v: Float) -> UInt8 { UInt8(max(0, min(1, v)) * 255) }
        var p = I3Pad()
        p.buttons = UInt16(truncatingIfNeeded: b)
        p.lt = trigger(g.leftTrigger.value)
        p.rt = trigger(g.rightTrigger.value)
        p.lx = axis(g.leftThumbstick.xAxis.value)
        p.ly = axis(g.leftThumbstick.yAxis.value)
        p.rx = axis(g.rightThumbstick.xAxis.value)
        p.ry = axis(g.rightThumbstick.yAxis.value)
        // iOS avisa varias veces por el mismo movimiento
        if p.buttons == last.buttons && p.lt == last.lt && p.rt == last.rt && p.lx == last.lx && p.ly == last.ly
            && p.rx == last.rx && p.ry == last.ry { return }
        last = p
        if GameStream.shared.isActive { i3_send_pad(GameStream.shared.core, &p) }
    }
}
