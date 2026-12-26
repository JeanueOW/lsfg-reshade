struct Vertex {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

Vertex fullscreen(uint id : SV_VertexID) {
    Vertex v;
    v.uv = float2((id << 1) & 2, id & 2);
    v.position = float4(v.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return v;
}

Texture2D<float4> source : register(t0);
SamplerState nearest : register(s0);

float4 copy_color(Vertex v) : SV_Target { return source.Sample(nearest, v.uv); }
float4 swap_rb(Vertex v) : SV_Target { return copy_color(v).bgra; }

static const float m1 = 2610.0 / 16384;
static const float m2 = 2523.0 / 32;
static const float c1 = 3424.0 / 4096;
static const float c2 = 2413.0 / 128;
static const float c3 = 2392.0 / 128;
// Keep BT.2020 primaries. Mixing channels before FP16 storage loses low PQ codes.
float4 decode_pq(Vertex v) : SV_Target {
    float4 color = copy_color(v);
    float3 p = pow(saturate(color.rgb), 1 / m2);
    float3 light = pow(max(p - c1, 0) / (c2 - c3 * p), 1 / m1);
    return float4(light * 125, color.a);
}

float4 decode_pq_half(Vertex v) : SV_Target {
    // Some render targets truncate instead of rounding. Round to nearest
    // even before storage, with a fixed step of 2^-24 below the normal range.
    float4 color = decode_pq(v);
    uint4 bits = asuint(color);
    uint4 rounded = (bits + 0xfffu + ((bits >> 13) & 1u)) & 0xffffe000u;
    return abs(color) < (1.0 / 16384) ? round(color * 16777216) / 16777216 : asfloat(rounded);
}

float4 encode_pq(Vertex v) : SV_Target {
    float4 color = copy_color(v);
    float3 p = pow(saturate(color.rgb / 125), m1);
    return float4(pow((c1 + c2 * p) / (1 + c3 * p), m2), color.a);
}
