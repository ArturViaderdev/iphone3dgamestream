import MetalKit
import UIKit
import CoreVideo

/// Debe coincidir con Shaders.metal
struct Uniforms3D {
    var contentAspect: Float
    var viewAspect: Float
    var scale: Float
    var stereo: Int32
    var swapEyes: Int32
    var outputStereo: Int32
    var fullRange: Int32
    var bt601: Int32
    var hasVideo: Int32
}

/// Dibuja el fotograma actual: en la vista previa del móvil (MTKView) o en las gafas (GlassesView).
/// En las gafas (32:9) pone cada ojo en su mitad; en la vista previa del móvil enseña el ojo izquierdo.
final class Renderer3D: NSObject, MTKViewDelegate {
    private let queue: MTLCommandQueue
    private let pipeline: MTLRenderPipelineState
    private var cache: CVMetalTextureCache?
    private let dummyY: MTLTexture
    private let dummyC: MTLTexture
    private let isPreview: Bool
    private var frames = 0

    let device: MTLDevice

    init?(preview: Bool) {
        guard let device = MTLCreateSystemDefaultDevice(),
              let queue = device.makeCommandQueue(),
              let lib = device.makeDefaultLibrary() else { return nil }
        let desc = MTLRenderPipelineDescriptor()
        desc.vertexFunction = lib.makeFunction(name: "fullscreenVertex")
        desc.fragmentFunction = lib.makeFunction(name: "stereoFragment")
        desc.colorAttachments[0].pixelFormat = .bgra8Unorm
        guard let pipeline = try? device.makeRenderPipelineState(descriptor: desc) else { return nil }
        func tiny(_ f: MTLPixelFormat) -> MTLTexture? {
            device.makeTexture(descriptor: .texture2DDescriptor(pixelFormat: f, width: 1, height: 1, mipmapped: false))
        }
        guard let y = tiny(.r8Unorm), let c = tiny(.rg8Unorm) else { return nil }
        self.device = device
        self.queue = queue
        self.pipeline = pipeline
        self.dummyY = y
        self.dummyC = c
        self.isPreview = preview
        super.init()
        CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, device, nil, &cache)
    }

    /// Vista previa del móvil
    convenience init?(view: MTKView) {
        self.init(preview: true)
        view.device = device
        view.colorPixelFormat = .bgra8Unorm
        view.framebufferOnly = true
        view.clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 1)
        view.delegate = self
    }

    func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {}

    func draw(in view: MTKView) {
        let game = GameStream.shared
        // Con las gafas puestas mandan ellas; la vista previa sólo enseña lo que ya se ve
        if game.externalScreen == nil { game.advance() }
        guard let pass = view.currentRenderPassDescriptor, let drawable = view.currentDrawable else { return }
        render(pass: pass, drawable: drawable, size: view.drawableSize)
    }

    func render(pass: MTLRenderPassDescriptor, drawable: CAMetalDrawable, size: CGSize) {
        let game = GameStream.shared
        let frame = game.currentFrame

        var texY: CVMetalTexture?
        var texC: CVMetalTexture?
        var fullRange = false
        var tenBit = false
        if let pb = frame, let cache, CVPixelBufferGetPlaneCount(pb) >= 2 {
            let fmt = CVPixelBufferGetPixelFormatType(pb)
            tenBit = fmt == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange
                || fmt == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
            fullRange = fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                || fmt == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
            CVMetalTextureCacheCreateTextureFromImage(kCFAllocatorDefault, cache, pb, nil,
                                                      tenBit ? .r16Unorm : .r8Unorm,
                                                      CVPixelBufferGetWidthOfPlane(pb, 0),
                                                      CVPixelBufferGetHeightOfPlane(pb, 0), 0, &texY)
            CVMetalTextureCacheCreateTextureFromImage(kCFAllocatorDefault, cache, pb, nil,
                                                      tenBit ? .rg16Unorm : .rg8Unorm,
                                                      CVPixelBufferGetWidthOfPlane(pb, 1),
                                                      CVPixelBufferGetHeightOfPlane(pb, 1), 1, &texC)
        }
        frames += 1
        if frames % 600 == 0, let cache { CVMetalTextureCacheFlush(cache, 0) }

        guard let cmd = queue.makeCommandBuffer(),
              let enc = cmd.makeRenderCommandEncoder(descriptor: pass) else { return }

        let y = texY.flatMap { CVMetalTextureGetTexture($0) }
        let c = texC.flatMap { CVMetalTextureGetTexture($0) }
        let outStereo = !isPreview && size.height > 0 && size.width / size.height > 2.5
        let viewW = outStereo ? size.width / 2 : size.width
        // Cada ojo es la mitad del fotograma, 16:9. NVENC convierte con la matriz BT.601 y así lo marca
        let matrix = frame.flatMap { CVBufferCopyAttachment($0, kCVImageBufferYCbCrMatrixKey, nil) } as? String
        var u = Uniforms3D(
            contentAspect: 16.0 / 9.0,
            viewAspect: Float(viewW / max(size.height, 1)),
            scale: isPreview ? 1 : game.screenScale,
            stereo: 1,
            swapEyes: game.swapEyes ? 1 : 0,
            outputStereo: outStereo ? 1 : 0,
            fullRange: fullRange ? 1 : 0,
            bt601: matrix == nil || matrix == (kCVImageBufferYCbCrMatrix_ITU_R_601_4 as String) ? 1 : 0,
            hasVideo: (y != nil && c != nil) ? 1 : 0)

        enc.setRenderPipelineState(pipeline)
        enc.setFragmentTexture(y ?? dummyY, index: 0)
        enc.setFragmentTexture(c ?? dummyC, index: 1)
        enc.setFragmentBytes(&u, length: MemoryLayout<Uniforms3D>.stride, index: 0)
        enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        enc.endEncoding()

        let keep: [Any?] = [texY, texC, frame]
        cmd.addCompletedHandler { _ in _ = keep }
        cmd.present(drawable)
        cmd.commit()
    }
}

/// La imagen de las gafas. Se dibuja en un hilo propio, al ritmo de la pantalla de las gafas y no al del
/// iPhone: así lo que haga la interfaz del móvil no retrasa ningún fotograma.
final class GlassesView: UIView {
    override class var layerClass: AnyClass { CAMetalLayer.self }
    private var metal: CAMetalLayer { layer as! CAMetalLayer }
    private let renderer = Renderer3D(preview: false)
    private var loop: GlassesLoop?

    func start(on screen: UIScreen) {
        guard loop == nil, let renderer else { return }
        metal.device = renderer.device
        metal.pixelFormat = .bgra8Unorm
        metal.framebufferOnly = true
        metal.isOpaque = true
        loop = GlassesLoop(screen: screen, layer: metal, renderer: renderer)
    }
    func stop() {
        loop?.stop()
        loop = nil
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        guard let screen = window?.windowScene?.screen else { return }
        let size = DisplayManager.pixelSize(of: screen)
        metal.contentsScale = screen.scale
        if metal.drawableSize != size { metal.drawableSize = size }
    }
}

private final class GlassesLoop: NSObject {
    private let layer: CAMetalLayer
    private let renderer: Renderer3D
    private var link: CADisplayLink?
    private var observers: [NSObjectProtocol] = []

    init(screen: UIScreen, layer: CAMetalLayer, renderer: Renderer3D) {
        self.layer = layer
        self.renderer = renderer
        super.init()
        let link = screen.displayLink(withTarget: self, selector: #selector(tick))
            ?? CADisplayLink(target: self, selector: #selector(tick))
        link.preferredFrameRateRange = CAFrameRateRange(minimum: 60, maximum: 60, preferred: 60)
        self.link = link
        let thread = Thread {
            link.add(to: .current, forMode: .default)
            while !Thread.current.isCancelled, RunLoop.current.run(mode: .default, before: Date(timeIntervalSinceNow: 0.5)) {}
        }
        thread.name = "gafas"
        thread.qualityOfService = .userInteractive
        thread.start()
        self.thread = thread
        // En segundo plano iOS no deja usar la gráfica
        let nc = NotificationCenter.default
        observers = [
            nc.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil, queue: .main) { [weak link] _ in link?.isPaused = true },
            nc.addObserver(forName: UIApplication.willEnterForegroundNotification, object: nil, queue: .main) { [weak link] _ in link?.isPaused = false }
        ]
    }
    private var thread: Thread?

    func stop() {
        observers.forEach { NotificationCenter.default.removeObserver($0) }
        link?.invalidate()
        link = nil
        thread?.cancel()
    }

    @objc private func tick() {
        autoreleasepool {
            GameStream.shared.advance()
            guard layer.drawableSize.width > 0, let drawable = layer.nextDrawable() else { return }
            let pass = MTLRenderPassDescriptor()
            pass.colorAttachments[0].texture = drawable.texture
            pass.colorAttachments[0].loadAction = .clear
            pass.colorAttachments[0].clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 1)
            pass.colorAttachments[0].storeAction = .store
            renderer.render(pass: pass, drawable: drawable,
                            size: CGSize(width: drawable.texture.width, height: drawable.texture.height))
        }
    }
}
