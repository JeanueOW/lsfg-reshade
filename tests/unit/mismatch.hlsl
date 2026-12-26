Texture2D<float4> input_color : register(t0);
RWTexture2D<float4> output_color : register(u0);

[numthreads(4, 4, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    output_color[id.xy] = input_color.Load(int3(id.xy, 0));
}
