import UIKit

/// Barra de volumen 0–200 % con una marca bien visible en el 100 %.
/// Por encima del 100 % la barra se pone naranja (amplificación con limitador).
final class VolumeControl: UIView {
    static let maxVolume: Float = 2

    let slider = UISlider()
    private let tick = UIView()
    private let tickLabel = UILabel()
    private let valueLabel = UILabel()
    private let haptic = UISelectionFeedbackGenerator()
    private var wasAbove = false
    var onChange: ((Float) -> Void)?

    var value: Float {
        get { slider.value }
        set {
            guard !slider.isTracking else { return }
            slider.value = newValue
            refresh()
        }
    }
    var isTracking: Bool { slider.isTracking }

    override init(frame: CGRect) {
        super.init(frame: frame)
        slider.minimumValue = 0
        slider.maximumValue = Self.maxVolume
        slider.minimumValueImage = UIImage(systemName: "speaker.fill")
        slider.maximumValueImage = UIImage(systemName: "speaker.wave.3.fill")
        slider.tintColor = .white
        slider.translatesAutoresizingMaskIntoConstraints = false
        slider.addAction(UIAction { [weak self] _ in self?.changed() }, for: .valueChanged)
        addSubview(slider)

        tick.backgroundColor = .systemYellow
        tick.layer.cornerRadius = 1.5
        tick.isUserInteractionEnabled = false
        addSubview(tick)

        tickLabel.text = "100 %"
        tickLabel.font = .systemFont(ofSize: 11, weight: .bold)
        tickLabel.textColor = .systemYellow
        tickLabel.sizeToFit()
        addSubview(tickLabel)

        valueLabel.font = .monospacedDigitSystemFont(ofSize: 12, weight: .semibold)
        valueLabel.textColor = .secondaryLabel
        valueLabel.textAlignment = .right
        valueLabel.translatesAutoresizingMaskIntoConstraints = false
        addSubview(valueLabel)

        NSLayoutConstraint.activate([
            slider.leadingAnchor.constraint(equalTo: leadingAnchor),
            slider.trailingAnchor.constraint(equalTo: trailingAnchor),
            slider.topAnchor.constraint(equalTo: topAnchor, constant: 16),
            slider.bottomAnchor.constraint(equalTo: bottomAnchor),
            valueLabel.trailingAnchor.constraint(equalTo: trailingAnchor),
            valueLabel.topAnchor.constraint(equalTo: topAnchor),
        ])
        refresh()
    }
    required init?(coder: NSCoder) { fatalError() }

    override func layoutSubviews() {
        super.layoutSubviews()
        // posición del 100 %: el centro del botón de la barra cuando vale 1
        let b = slider.convert(slider.bounds, to: self)
        let track = slider.trackRect(forBounds: slider.bounds)
        let thumb = slider.thumbRect(forBounds: slider.bounds, trackRect: track, value: 1)
        let x = b.minX + thumb.midX
        let midY = b.minY + track.midY
        tick.frame = CGRect(x: x - 1.5, y: midY - 11, width: 3, height: 22)
        tickLabel.center = CGPoint(x: x, y: b.minY - 6)
        bringSubviewToFront(slider)   // el botón de la barra por encima de la marca
    }

    private func changed() {
        var v = slider.value
        // se engancha al 100 % para volver fácil a él
        if abs(v - 1) < 0.04 { v = 1; slider.value = 1 }
        let above = v > 1
        if above != wasAbove { haptic.selectionChanged() }
        refresh()
        onChange?(v)
    }

    private func refresh() {
        let v = slider.value
        wasAbove = v > 1.0001
        slider.minimumTrackTintColor = wasAbove ? .systemOrange : .white
        valueLabel.text = String(format: "%.0f %%", v * 100)
        valueLabel.textColor = wasAbove ? .systemOrange : .secondaryLabel
        tickLabel.alpha = abs(v - 1) < 0.001 ? 1 : 0.85
    }
}
