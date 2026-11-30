// Must match FlowMaterialUniform in engine.c and the SDL GPU renderer's
// textured vertex shader. Combine the sampler for Vulkan descriptor set 2.
#ifdef __spirv__
[[vk::combinedImageSampler]]
#endif
Texture2D spriteTexture : register(t0, space2);
#ifdef __spirv__
[[vk::combinedImageSampler]]
#endif
SamplerState spriteSampler : register(s0, space2);

cbuffer Material : register(b0, space3)
{
    float4 steps[8];
    float4 settings; // x: flash amount, y: active step count
};

float4 main(float4 tint : COLOR0, float2 uv : TEXCOORD0) : SV_Target
{
    float4 color = spriteTexture.Sample(spriteSampler, uv) * tint;
    for (int i = 0; i < int(settings.y); ++i) {
        float4 step = steps[i];
        if (step.w == 1)
            color.rgb *= step.rgb;
        else if (step.w == 2)
            color.rgb = lerp(color.rgb, step.rgb, settings.x);
        else if (step.w == 3)
            color.rgb = dot(color.rgb, float3(0.2126, 0.7152, 0.0722)).xxx;
    }
    return color;
}
