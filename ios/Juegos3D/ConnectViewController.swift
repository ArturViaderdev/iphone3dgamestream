import UIKit

/// Pantalla de inicio: gafas, PCs encontrados y ajustes
final class ConnectViewController: UITableViewController {
    private enum Section: Int, CaseIterable { case status, pcs, settings }

    private let game = GameStream.shared
    private var pcs: [GamePC] = []
    private var searched = false
    private var searching = false      // hay una búsqueda en marcha
    private var visible = false

    /// PCs añadidos a mano (por ejemplo, en otra subred)
    private var manual: [String] {
        get { UserDefaults.standard.stringArray(forKey: "manualPCs") ?? [] }
        set { UserDefaults.standard.set(newValue, forKey: "manualPCs") }
    }

    init() { super.init(style: .insetGrouped) }
    required init?(coder: NSCoder) { fatalError() }

    override func viewDidLoad() {
        super.viewDidLoad()
        title = "Juegos 3D"
        for n in [GameStream.changed, GameStream.screenChanged] {
            NotificationCenter.default.addObserver(self, selector: #selector(refresh), name: n, object: nil)
        }
        NotificationCenter.default.addObserver(self, selector: #selector(search),
                                               name: UIApplication.didBecomeActiveNotification, object: nil)
    }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        visible = true
        search()
    }
    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        visible = false
    }

    @objc private func refresh() { if visible { tableView.reloadData() } }

    /// Busca mientras esta pantalla está a la vista
    @objc private func search() {
        guard visible, !searching, UIApplication.shared.applicationState == .active else { return }
        searching = true
        let extra = manual
        DispatchQueue.global(qos: .userInitiated).async {
            var found = GameStream.discover()
            for ip in extra where !found.contains(where: { $0.ip == ip }) {
                if let json = GameStream.request(ip, GameStream.port, "status", timeout: 1500), let pc = GamePC.parse(json, ip: ip) {
                    found.append(pc)
                }
            }
            found.sort { $0.name < $1.name }
            DispatchQueue.main.async {
                self.searching = false
                if self.pcs != found || !self.searched {
                    self.pcs = found
                    self.searched = true
                    self.refresh()
                }
                DispatchQueue.main.asyncAfter(deadline: .now() + 2) { self.search() }
            }
        }
    }

    // MARK: - Tabla

    override func numberOfSections(in tableView: UITableView) -> Int { Section.allCases.count }

    override func tableView(_ tableView: UITableView, numberOfRowsInSection section: Int) -> Int {
        switch Section(rawValue: section)! {
        case .status: return 2
        case .pcs: return max(pcs.count, 1) + 1
        case .settings: return 3
        }
    }

    override func tableView(_ tableView: UITableView, titleForHeaderInSection section: Int) -> String? {
        switch Section(rawValue: section)! {
        case .status: return nil
        case .pcs: return "Ordenadores"
        case .settings: return "Ajustes"
        }
    }

    override func tableView(_ tableView: UITableView, titleForFooterInSection section: Int) -> String? {
        switch Section(rawValue: section)! {
        case .status:
            return nil
        case .pcs:
            return "Abre el juego en el PC con iphone3d-run. Puedes tocar el PC antes o después de abrirlo."
        case .settings:
            return "La calidad es el máximo: si la Wi-Fi no da para tanto, baja sola un rato. "
                + "«Movimiento fluido» enseña todos los fotogramas en orden, con la espera justa para tu Wi-Fi; sin él hay "
                + "algo menos de latencia, pero se notan saltos al girar."
        }
    }

    override func tableView(_ tableView: UITableView, cellForRowAt indexPath: IndexPath) -> UITableViewCell {
        let cell = UITableViewCell(style: .default, reuseIdentifier: nil)
        var c = UIListContentConfiguration.subtitleCell()
        c.secondaryTextProperties.color = .secondaryLabel
        cell.selectionStyle = .none
        switch Section(rawValue: indexPath.section)! {
        case .status:
            if indexPath.row == 0 {
                let g = GlassesStatus.current
                c.image = UIImage(systemName: "eyeglasses")
                c.text = "Gafas"
                c.secondaryText = g.text
                c.imageProperties.tintColor = g.color
            } else {
                c.image = UIImage(systemName: "gamecontroller.fill")
                c.text = "Mando"
                c.secondaryText = Gamepad.shared.inUse ? "\(Gamepad.shared.name ?? "Mando") (en el iPhone)" : "El del PC"
                c.imageProperties.tintColor = Gamepad.shared.inUse ? .systemGreen : .secondaryLabel
            }
        case .pcs:
            if indexPath.row < pcs.count {
                let pc = pcs[indexPath.row]
                c.image = UIImage(systemName: "desktopcomputer")
                c.text = pc.name
                var line = pc.ip + (pc.game.isEmpty ? " · sin juego abierto" : " · " + pc.gameTitle)
                if Gamepad.shared.inUse && !pc.gamepad { line += "\nEl PC no deja crear el mando virtual: ejecuta allí install.sh" }
                c.secondaryText = line
                cell.accessoryType = .disclosureIndicator
                cell.selectionStyle = .default
            } else if indexPath.row == 0 {
                c.image = UIImage(systemName: "wifi")
                c.text = searched ? "No se ha encontrado ningún PC" : "Buscando…"
                c.secondaryText = searched ? "¿Está encendido, en la misma red y con iphone3dstreamd? Si iOS pregunta por la red local, acepta." : nil
            } else {
                c.image = UIImage(systemName: "plus")
                c.text = "Añadir por dirección IP…"
                c.textProperties.color = .systemBlue
                cell.selectionStyle = .default
            }
        case .settings:
            if indexPath.row == 0 {
                c.text = "Calidad"
                let b = UIButton(configuration: .plain())
                b.setTitle(QualityMenu.title(game.bitrate), for: .normal)
                b.menu = UIMenu(children: QualityMenu.items())
                b.showsMenuAsPrimaryAction = true
                b.sizeToFit()
                cell.accessoryView = b
            } else if indexPath.row == 1 {
                c.text = "Mando del iPhone"
                c.secondaryText = "Opcional: sin él se usa el del PC"
                let s = UISwitch()
                s.isOn = Gamepad.shared.enabled
                s.addAction(UIAction { [weak s] _ in Gamepad.shared.enabled = s?.isOn ?? true }, for: .valueChanged)
                cell.accessoryView = s
            } else {
                c.text = "Movimiento fluido"
                let s = UISwitch()
                s.isOn = game.smooth
                s.addAction(UIAction { [weak s] _ in GameStream.shared.smooth = s?.isOn ?? false }, for: .valueChanged)
                cell.accessoryView = s
            }
        }
        cell.contentConfiguration = c
        return cell
    }

    override func tableView(_ tableView: UITableView, didSelectRowAt indexPath: IndexPath) {
        tableView.deselectRow(at: indexPath, animated: true)
        guard Section(rawValue: indexPath.section) == .pcs else { return }
        if indexPath.row < pcs.count {
            open(pcs[indexPath.row])
        } else if indexPath.row == max(pcs.count, 1) {
            askAddress()
        }
    }

    override func tableView(_ tableView: UITableView,
                            trailingSwipeActionsConfigurationForRowAt indexPath: IndexPath) -> UISwipeActionsConfiguration? {
        guard Section(rawValue: indexPath.section) == .pcs, indexPath.row < pcs.count,
              manual.contains(pcs[indexPath.row].ip) else { return nil }
        let ip = pcs[indexPath.row].ip
        return UISwipeActionsConfiguration(actions: [
            UIContextualAction(style: .destructive, title: "Quitar") { [weak self] _, _, done in
                self?.manual.removeAll { $0 == ip }
                self?.pcs.removeAll { $0.ip == ip }
                self?.refresh()
                done(true)
            }
        ])
    }

    private func open(_ pc: GamePC) {
        Gamepad.shared.announce()
        game.play(pc)
        navigationController?.pushViewController(PlayViewController(), animated: true)
    }

    private func askAddress() {
        let a = UIAlertController(title: "Dirección del PC", message: "La que enseña install.sh al terminar", preferredStyle: .alert)
        a.addTextField { f in
            f.placeholder = "192.168.1.50"
            f.keyboardType = .URL
            f.autocorrectionType = .no
            f.autocapitalizationType = .none
        }
        a.addAction(UIAlertAction(title: "Cancelar", style: .cancel))
        a.addAction(UIAlertAction(title: "Conectar", style: .default) { [weak self, weak a] _ in
            let ip = (a?.textFields?.first?.text ?? "").trimmingCharacters(in: .whitespaces)
            if !ip.isEmpty { self?.add(ip) }
        })
        present(a, animated: true)
    }

    private func add(_ ip: String) {
        DispatchQueue.global(qos: .userInitiated).async {
            let pc = GameStream.request(ip, GameStream.port, "status", timeout: 3000).flatMap { GamePC.parse($0, ip: ip) }
            DispatchQueue.main.async {
                guard let pc else {
                    let a = UIAlertController(title: "No contesta", message: "En \(ip) no responde iphone3dstreamd (puerto \(I3_PORT)).",
                                              preferredStyle: .alert)
                    a.addAction(UIAlertAction(title: "Vale", style: .default))
                    self.present(a, animated: true)
                    return
                }
                if !self.manual.contains(ip) { self.manual.append(ip) }
                self.open(pc)
            }
        }
    }
}

/// Resolución de las gafas, para los avisos
struct GlassesStatus {
    let text: String
    let color: UIColor

    static var current: GlassesStatus {
        guard let screen = GameStream.shared.externalScreen else {
            return GlassesStatus(text: "No conectadas (USB-C)", color: .secondaryLabel)
        }
        let s = DisplayManager.pixelSize(of: screen)
        let res = "\(Int(s.width))×\(Int(s.height))"
        return DisplayManager.is3D(screen)
            ? GlassesStatus(text: "\(res) · 3D", color: .systemGreen)
            : GlassesStatus(text: "\(res) · 2D — activa el 3D en las gafas", color: .systemYellow)
    }
}

enum QualityMenu {
    static func title(_ mbps: Int) -> String { mbps == 0 ? "Automática" : "\(mbps) Mb/s" }
    static func items() -> [UIMenuElement] {
        GameStream.bitrates.map { b in
            UIAction(title: b == 0 ? "Automática (60 Mb/s)" : title(b), state: GameStream.shared.bitrate == b ? .on : .off) { _ in
                GameStream.shared.bitrate = b
            }
        }
    }
}
