struct RectangleInstance
{
    float4 Bounds;
    float4 Color;
    row_major float4x4 Transform;
    float4 ClipRectPixels;
    float4 RoundedRectLocal;
    float CornerRadiusLocal;
    uint3 Padding;
};

StructuredBuffer<RectangleInstance> RectangleInstances : register(t0);

cbuffer ViewportConstants : register(b0)
{
    float2 ViewportSizePixels;
};

struct PixelInput
{
    float4 Position : SV_POSITION;
    float4 Color : COLOR0;
    nointerpolation float4 ClipRectPixels : TEXCOORD0;
    nointerpolation float4 RoundedRectLocal : TEXCOORD1;
    nointerpolation float CornerRadiusLocal : TEXCOORD2;
    float2 RoundedPosition : TEXCOORD3;
};

PixelInput VSMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    static const float2 Corners[6] =
    {
        float2(0.0F, 0.0F),
        float2(1.0F, 0.0F),
        float2(0.0F, 1.0F),
        float2(0.0F, 1.0F),
        float2(1.0F, 0.0F),
        float2(1.0F, 1.0F)
    };

    RectangleInstance rectangle = RectangleInstances[instanceId];
    const float2 localPosition =
        rectangle.Bounds.xy + Corners[vertexId] * rectangle.Bounds.zw;
    const float3 pixelPosition = mul(
        float4(localPosition, 0.0F, 1.0F),
        rectangle.Transform).xyz;
    const float2 normalizedDeviceCoordinates = float2(
        pixelPosition.x / ViewportSizePixels.x * 2.0F - 1.0F,
        1.0F - pixelPosition.y / ViewportSizePixels.y * 2.0F);

    PixelInput output;
    output.Position = float4(normalizedDeviceCoordinates, pixelPosition.z, 1.0F);
    output.Color = rectangle.Color;
    output.ClipRectPixels = rectangle.ClipRectPixels;
    output.RoundedRectLocal = rectangle.RoundedRectLocal;
    output.CornerRadiusLocal = rectangle.CornerRadiusLocal;
    output.RoundedPosition =
        (Corners[vertexId] - 0.5F) * rectangle.RoundedRectLocal.zw;
    return output;
}

static const uint NoTextureIndex = 0xFFFFFFFFu;
// VisualInstance::Duotone.z bit: the texel's dark and light draw in two colours (ImageDuotone).
static const uint DuotoneEnabled = 1u << 24;
// The smallest step of a packed level, so a level of zero or two equal levels still divide.
static const float PackedUnitStep = 1.0F / 255.0F;

struct VisualInstance
{
    float4 Bounds;
    float4 Color;
    row_major float4x4 Transform;
    float4 UvTransform;
    float4 ClipRectPixels;
    float4 RoundedRectLocal;
    float CornerRadiusLocal;
    uint TextureIndex;
    // ImageDuotone as PackedDuotone (Visual2DRendering.cpp): the dark colour, the light colour and the levels.
    uint3 Duotone;
    // 1 when the texture's colours are multiplied by their alpha already.
    uint Premultiplied;
    uint2 Padding;
};

StructuredBuffer<VisualInstance> VisualInstances : register(t0);
Texture2D VisualTextures[64] : register(t0);
SamplerState VisualSampler : register(s0);

struct ImagePixelInput
{
    float4 Position : SV_POSITION;
    float2 Uv : TEXCOORD0;
    float4 Color : COLOR0;
    nointerpolation uint TextureIndex : TEXCOORD1;
    nointerpolation float4 ClipRectPixels : TEXCOORD2;
    nointerpolation float4 RoundedRectLocal : TEXCOORD3;
    nointerpolation float CornerRadiusLocal : TEXCOORD4;
    float2 RoundedPosition : TEXCOORD5;
    nointerpolation uint3 Duotone : TEXCOORD6;
    nointerpolation uint Premultiplied : TEXCOORD7;
};

ImagePixelInput ImageVSMain(
    uint vertexId : SV_VertexID,
    uint instanceId : SV_InstanceID)
{
    static const float2 Corners[6] =
    {
        float2(0.0F, 0.0F),
        float2(1.0F, 0.0F),
        float2(0.0F, 1.0F),
        float2(0.0F, 1.0F),
        float2(1.0F, 0.0F),
        float2(1.0F, 1.0F)
    };

    const VisualInstance visual = VisualInstances[instanceId];
    const float2 localPosition =
        visual.Bounds.xy + Corners[vertexId] * visual.Bounds.zw;
    const float3 pixelPosition = mul(
        float4(localPosition, 0.0F, 1.0F),
        visual.Transform).xyz;
    const float2 normalizedDeviceCoordinates = float2(
        pixelPosition.x / ViewportSizePixels.x * 2.0F - 1.0F,
        1.0F - pixelPosition.y / ViewportSizePixels.y * 2.0F);

    ImagePixelInput output;
    output.Position = float4(normalizedDeviceCoordinates, pixelPosition.z, 1.0F);
    output.Uv = Corners[vertexId] * visual.UvTransform.xy +
        visual.UvTransform.zw;
    output.Color = visual.Color;
    output.TextureIndex = visual.TextureIndex;
    output.Duotone = visual.Duotone;
    output.Premultiplied = visual.Premultiplied;
    output.ClipRectPixels = visual.ClipRectPixels;
    output.RoundedRectLocal = visual.RoundedRectLocal;
    output.CornerRadiusLocal = visual.CornerRadiusLocal;
    output.RoundedPosition =
        (Corners[vertexId] - 0.5F) * visual.RoundedRectLocal.zw;
    return output;
}

// Four bytes as 0..1 each, the lowest byte first.
float4 UnpackUnits(uint packed)
{
    return float4(
        packed & 0xFFu,
        (packed >> 8) & 0xFFu,
        (packed >> 16) & 0xFFu,
        (packed >> 24) & 0xFFu) * PackedUnitStep;
}

// The texel in the two colours of an ImageDuotone: its luminance picks the colour, its alpha the shape.
float4 DuotoneColor(float4 texel, uint3 packed)
{
    const float4 dark = UnpackUnits(packed.x);
    const float4 light = UnpackUnits(packed.y);
    // Dark level, light level, opaque alpha.
    const float3 levels = UnpackUnits(packed.z).xyz;
    const float luminance = dot(texel.rgb, float3(0.2126F, 0.7152F, 0.0722F));
    const float4 mapped = lerp(
        dark,
        light,
        saturate((luminance - levels.x) / max(levels.y - levels.x, PackedUnitStep)));
    const float shape = saturate(texel.a / max(levels.z, PackedUnitStep));
    return float4(mapped.rgb, mapped.a * shape);
}

float4 ImagePSMain(ImagePixelInput input) : SV_TARGET
{
    clip(input.Position.x - input.ClipRectPixels.x);
    clip(input.Position.y - input.ClipRectPixels.y);
    clip(input.ClipRectPixels.z - input.Position.x);
    clip(input.ClipRectPixels.w - input.Position.y);
    if (input.CornerRadiusLocal > 0.0F)
    {
        const float2 halfSize = input.RoundedRectLocal.zw * 0.5F;
        const float2 distanceFromCore =
            abs(input.RoundedPosition) -
            (halfSize - input.CornerRadiusLocal);
        const float signedDistance =
            length(max(distanceFromCore, 0.0F)) +
            min(max(distanceFromCore.x, distanceFromCore.y), 0.0F) -
            input.CornerRadiusLocal;
        clip(-signedDistance);
    }
    if (input.TextureIndex == NoTextureIndex)
    {
        return input.Color;
    }

    float4 texel = VisualTextures[NonUniformResourceIndex(input.TextureIndex)].Sample(
        VisualSampler,
        input.Uv);
    // The blend multiplies by alpha, so a texture that did it already gets its own colour back first.
    if (input.Premultiplied != 0u)
    {
        texel.rgb = saturate(texel.rgb / max(texel.a, PackedUnitStep));
    }
    if ((input.Duotone.z & DuotoneEnabled) != 0u)
    {
        return DuotoneColor(texel, input.Duotone) * input.Color;
    }

    return texel * input.Color;
}

float4 PSMain(PixelInput input) : SV_TARGET
{
    clip(input.Position.x - input.ClipRectPixels.x);
    clip(input.Position.y - input.ClipRectPixels.y);
    clip(input.ClipRectPixels.z - input.Position.x);
    clip(input.ClipRectPixels.w - input.Position.y);
    if (input.CornerRadiusLocal > 0.0F)
    {
        const float2 halfSize = input.RoundedRectLocal.zw * 0.5F;
        const float2 distanceFromCore =
            abs(input.RoundedPosition) -
            (halfSize - input.CornerRadiusLocal);
        const float signedDistance =
            length(max(distanceFromCore, 0.0F)) +
            min(max(distanceFromCore.x, distanceFromCore.y), 0.0F) -
            input.CornerRadiusLocal;
        clip(-signedDistance);
    }
    return input.Color;
}
