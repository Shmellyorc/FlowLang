struct SpriteVertex {
    float2 position : ATTR0;
    float2 uv : ATTR1;
    float4 tint : ATTR2;
    float4 bounds : ATTR3;
};

struct SpritePixel {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 tint : COLOR0;
    nointerpolation float4 bounds : TEXCOORD1;
};

Texture2D<float4> image : register(t0);
SamplerState imageSampler : register(s0);

SpritePixel spriteVertex(SpriteVertex input) {
    SpritePixel output;
    output.position = float4(input.position, 0, 1);
    output.uv = input.uv;
    output.tint = input.tint;
    output.bounds = input.bounds;
    return output;
}

float4 spritePixel(SpritePixel input) : SV_Target {
    float4 pixel = image.Sample(imageSampler, clamp(input.uv, input.bounds.xy, input.bounds.zw));
    return float4(pixel.rgb * input.tint.rgb * input.tint.a, pixel.a * input.tint.a);
}

struct ViewportPixel {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

ViewportPixel viewportVertex(uint index : SV_VertexID) {
    ViewportPixel output;
    output.uv = float2((index << 1) & 2, index & 2);
    output.position = float4(output.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
}

float4 viewportPixel(ViewportPixel input) : SV_Target {
    return image.Sample(imageSampler, input.uv);
}
