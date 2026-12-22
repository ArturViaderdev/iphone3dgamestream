#include <metal_stdlib>
using namespace metal;

// Debe coincidir con Uniforms3D de Renderer3D.swift
struct Uniforms3D {
    float contentAspect;  // proporción de la imagen de un ojo
    float viewAspect;     // proporción de la zona de un ojo en la pantalla
    float scale;          // tamaño de la imagen (1 = llenar)
    int stereo;           // 0 mono, 1 lado a lado, 2 arriba/abajo
    int swapEyes;
    int outputStereo;     // 1 = salida lado a lado (gafas en 3D)
    int fullRange;
    int bt601;
    int hasVideo;
};

struct VOut {
    float4 pos [[position]];
    float2 uv;
};

vertex VOut fullscreenVertex(uint vid [[vertex_id]]) {
    float2 p = float2((vid << 1) & 2, vid & 2);
    VOut o;
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = float2(p.x, 1.0 - p.y);
    return o;
}

fragment float4 stereoFragment(VOut in [[stage_in]],
                               texture2d<float> texY [[texture(0)]],
                               texture2d<float> texCbCr [[texture(1)]],
                               constant Uniforms3D& u [[buffer(0)]]) {
    constexpr sampler smp(address::clamp_to_edge, filter::linear);
    const float4 black = float4(0.0, 0.0, 0.0, 1.0);
    if (u.hasVideo == 0) return black;

    // ojo de este píxel y posición dentro de su mitad
    int eye = 0;
    float2 p = in.uv;
    if (u.outputStereo != 0) {
        eye = p.x < 0.5 ? 0 : 1;
        p.x = p.x < 0.5 ? p.x * 2.0 : p.x * 2.0 - 1.0;
    }

    // encajar la imagen del ojo manteniendo su proporción (bandas negras)
    float2 size = u.contentAspect > u.viewAspect ? float2(1.0, u.viewAspect / u.contentAspect)
                                                 : float2(u.contentAspect / u.viewAspect, 1.0);
    size *= u.scale;
    float2 q = (p - 0.5) / size + 0.5;
    if (q.x < 0.0 || q.x > 1.0 || q.y < 0.0 || q.y > 1.0) return black;

    // mitad del fotograma que corresponde a este ojo
    int se = (u.swapEyes != 0) ? 1 - eye : eye;
    if (u.stereo == 1) {
        q.x = (clamp(q.x, 0.0005, 0.9995) + float(se)) * 0.5;
    } else if (u.stereo == 2) {
        q.y = (clamp(q.y, 0.0005, 0.9995) + float(se)) * 0.5;
    }

    float y = texY.sample(smp, q).r;
    float2 c = texCbCr.sample(smp, q).rg;
    if (u.fullRange != 0) {
        c -= 0.5;
    } else {
        y = (y - 0.0627451) * 1.1643836;
        c = (c - 0.5019608) * 1.1383929;
    }
    float3 rgb = (u.bt601 != 0)
        ? float3(y + 1.402 * c.y, y - 0.344136 * c.x - 0.714136 * c.y, y + 1.772 * c.x)
        : float3(y + 1.5748 * c.y, y - 0.1873 * c.x - 0.4681 * c.y, y + 1.8556 * c.x);
    return float4(saturate(rgb), 1.0);
}
