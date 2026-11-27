// Brightness / gamma pass (OptionsMenu.ixx), compiled to BrightnessPS.h:
//   fxc /nologo /T ps_2_0 /E main /O3 /Vn kBrightnessPS /Fh BrightnessPS.h Brightness.hlsl
// c0.x = brightness (0.5 .. 1.5: the picture x the factor), c0.y = gamma / 2.2 (the picture as on a screen with that
// gamma: 2.2 = unchanged, lower = brighter mid-tones, higher = darker). Two separate settings.
sampler2D s0 : register(s0);
float4 c0 : register(c0);

float4 main(float2 uv : TEXCOORD0) : COLOR
{
    float3 c = saturate(tex2D(s0, uv).rgb * c0.x);
    return float4(pow(max(c, 0.00001), c0.y), 1.0);
}
