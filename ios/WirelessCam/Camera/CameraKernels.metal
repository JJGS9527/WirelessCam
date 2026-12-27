#include <metal_stdlib>
using namespace metal;

constexpr sampler linearPixel(coord::pixel, address::clamp_to_edge, filter::linear);

inline float falloff(float2 delta, float2 radius, float2 axis, float2 down) {
    float2 local = float2(dot(delta, axis), dot(delta, down)) / radius;
    float w = saturate(1.0f - dot(local, local));
    return w * w;
}

// Inverse sample map in sensor pixels. Keep the lens, eyes and jaw offsets in the
// face's local basis so portrait video never inherits a horizontal-only effect.
inline float2 samplePoint(float2 p, constant float4 *u) {
    float2 axis = u[6].xy, down = float2(-axis.y, axis.x);
    float eyes = u[7].x, width = u[7].y, gap = u[7].z;
    float2 d = float2(0.0f);
    if (u[2].x > 0.0f) {
        float2 radius = width * float2(0.34f, 0.44f);
        float left = falloff(p - u[4].xy, radius, axis, down);
        float right = falloff(p - u[4].zw, radius, axis, down);
        d += axis * ((right - left) * width * 0.049f * u[2].x);
    }
    if (u[2].y > 0.0f) {
        float2 radius = eyes * float2(0.42f, 0.34f);
        float2 l = p - u[3].xy, r = p - u[3].zw;
        d -= 0.27f * u[2].y * (l * falloff(l, radius, axis, down) + r * falloff(r, radius, axis, down));
    }
    if (u[2].z > 0.0f) {
        float2 n = p - u[5].xy;
        float strength = falloff(n, eyes * float2(0.38f, 0.48f), axis, down);
        d += axis * (dot(n, axis) * 0.36f * u[2].z * strength);
    }
    if (u[2].w != 0.0f) {
        float strength = falloff(p - u[5].zw, float2(width * 0.42f, gap * 1.36f), axis, down);
        strength *= smoothstep(0.04f, 0.52f, dot(p - u[6].zw, down) / gap);
        d -= down * (strength * gap * 0.265f * u[2].w);
    }
    return p + d;
}

inline float3 skin(texture2d<float, access::sample> input, float2 p, float3 c,
                   float3 amount, float radius) {
    float luma = dot(c, float3(0.299f, 0.587f, 0.114f));
    float cb = (c.b - luma) * 0.564f;
    float cr = (c.r - luma) * 0.713f;
    float mask = smoothstep(0.006f, 0.05f, cr) * (1.0f - smoothstep(0.17f, 0.26f, cr))
               * smoothstep(-0.21f, -0.14f, cb) * (1.0f - smoothstep(-0.01f, 0.035f, cb))
               * smoothstep(0.06f, 0.26f, luma) * (1.0f - smoothstep(0.86f, 1.0f, luma));
    if (mask < 0.003f) return c;
    if (amount.x > 0.0f) {
        float3 sum = c;
        float weights = 1.0f;
        constexpr float2 offsets[] = {
            float2(1,0), float2(-1,0), float2(0,1), float2(0,-1),
            float2(1.5f,1.5f), float2(1.5f,-1.5f), float2(-1.5f,1.5f), float2(-1.5f,-1.5f)
        };
        for (int i = 0; i < 8; ++i) {
            float3 sample = input.sample(linearPixel, p + offsets[i] * radius).rgb;
            float3 delta = sample - c;
            float weight = 1.0f / (1.0f + dot(delta, delta) * 62.0f);
            sum += weight * sample;
            weights += weight;
        }
        c = mix(c, sum / weights, mask * amount.x * 0.89f);
    }
    c += mask * amount.y * 0.38f * c * (1.0f - c);
    c += mask * amount.z * float3(0.061f, -0.014f, 0.004f);
    return saturate(c);
}

kernel void cameraFrame(texture2d<float, access::sample> input [[texture(0)]],
                        texture2d<float, access::write> output [[texture(1)]],
                        constant float4 *u [[buffer(0)]],
                        uint2 gid [[thread_position_in_grid]]) {
    if (gid.x >= output.get_width() || gid.y >= output.get_height()) return;
    float2 size = float2(output.get_width(), output.get_height());
    float2 uv = (float2(gid) + 0.5f) / size;
    if (u[0].z > 0.0f) uv.x = 1.0f - uv.x;
    if (u[0].w > 0.0f) uv.y = 1.0f - uv.y;
    uv = (uv - 0.5f) / u[8].xy + 0.5f;
    if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f) {
        output.write(float4(float3(0.0f, 0.0f, 0.0f), 1.0f), gid);
        return;
    }
    float2 area = size * u[8].xy;
    if (u[8].z == 90.0f) {
        uv = float2(uv.y, 1.0f - uv.x);
        area = area.yx;
    } else if (u[8].z == 180.0f) {
        uv = 1.0f - uv;
    } else if (u[8].z == 270.0f) {
        uv = float2(1.0f - uv.y, uv.x);
        area = area.yx;
    }
    float2 scale = u[0].xy / area;
    float2 p = uv * u[0].xy;
    if (u[1].w > 0.0f) p = samplePoint(p, u);
    float3 c;
    if (scale.x > 2.0f) {
        float2 d = scale * 0.25f;
        c = (input.sample(linearPixel, p - d).rgb + input.sample(linearPixel, p + d).rgb +
             input.sample(linearPixel, p + float2(d.x, -d.y)).rgb +
             input.sample(linearPixel, p + float2(-d.x, d.y)).rgb) * 0.25f;
    } else {
        c = input.sample(linearPixel, p).rgb;
    }
    if (any(u[1].xyz > 0.0f)) c = skin(input, p, c, u[1].xyz, max(1.25f, u[0].y / 560.0f));
    output.write(float4(c, 1.0f), gid);
}
