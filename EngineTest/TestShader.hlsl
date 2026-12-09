#include "Common.hlsli"

struct VertexOut
{
    float4  HomogenousPosition   : SV_Position;
    float3  WorldPosition        : POSITION;
    float3  WorldNormal          : NORMAL;
    float3  WorldTangent         : TANGENT;
    float2  UV                   : TEXTURE;
};

//struct ElementStaticNormalTexture
//{
//    uint        ColorTSign;
//    uint16_t2   Normal;
//    uint16_t2   Tangent;
//    float2      UV;
//};

struct PixelOut
{
    float4 Color : SV_Target0;
};

#define ELementsTypePositionOnly                0x00
#define ELementsTypeStaticNormal                0x01
#define ELementsTypeStaticNormalTexture         0x03 // normal and texture bits set to 1
#define ELementsTypeStaticColor                 0x04
#define ELementsTypeSkeletal                    0x08
#define ELementsTypeSkeletalColor               ELementsTypeSkeletal | ELementsTypeStaticColor
#define ELementsTypeSkeletalNormal              ELementsTypeSkeletal | ELementsTypeStaticNormal
#define ELementsTypeSkeletalNormalColor         ELementsTypeSkeletalNormal | ELementsTypeStaticColor
#define ELementsTypeSkeletalNormalTexture       ELementsTypeSkeletal | ELementsTypeStaticNormalTexture
#define ELementsTypeSkeletalNormalTextureColor  ELementsTypeSkeletalNormalTexture | ELementsTypeStaticColor

// #ifndef ELEMENTS_TYPE
// #define ELEMENTS_TYPE ELementsTypeStaticNormalTexture
// #endif

// depends on compile-time definition
struct VertexElement
{
#if ELEMENTS_TYPE == ELementsTypeStaticNormal
    uint        ColorTSign;
    uint16_t2   Normal;
#elif ELEMENTS_TYPE == ELementsTypeStaticNormalTexture
    uint        ColorTSign;
    uint16_t2   Normal;
    uint16_t2   Tangent;
    float2      UV;
#elif ELEMENTS_TYPE == ELementsTypeStaticColor
#elif ELEMENTS_TYPE == ELementsTypeSkeletal
#elif ELEMENTS_TYPE == ELementsTypeSkeletalColor
#elif ELEMENTS_TYPE == ELementsTypeSkeletalNormal
#elif ELEMENTS_TYPE == ELementsTypeSkeletalNormalColor
#elif ELEMENTS_TYPE == ELementsTypeSkeletalNormalTexture
#elif ELEMENTS_TYPE == ELementsTypeSkeletalNormalTextureColor
#endif
};

ConstantBuffer<GlobalShaderData>                GlobalData          : register(b0, space0);
ConstantBuffer<PerObjectData>                   PerObjectBuffer     : register(b1, space0);
StructuredBuffer<float3>                        VertexPositions     : register(t0, space0);
StructuredBuffer<VertexElement>                 Elements            : register(t1, space0);

StructuredBuffer<DirectionalLightParameters>    DirectionalLights   : register(t3, space0);
StructuredBuffer<LightParameters>               CullableLights      : register(t4, space0);
StructuredBuffer<uint2>                         LightGrid           : register(t5, space0);
StructuredBuffer<uint>                          LightIndexList      : register(t6, space0);

const static float InvIntervals = 2.f / ((1 << 16) - 1);

#define TILE_SIZE 16
#define NO_LIGHT_ATTENUATION 1

float3 CalculateLighting(float3 N, float3 L, float3 V, float3 lightColor)
{
    const float NoL = dot(N, L);
    float specular = 0;
    
    if (NoL > 0.f)
    {
        const float3 R = reflect(-L, N);
        const float VoR = max(dot(V, R), 0.f);
        specular = saturate(NoL * pow(VoR, 4.f) * 0.5f);
    }
    return (max(0.f, NoL) + specular) * lightColor;
}


float3 PointLight(float3 N, float3 worldPosition, float3 V, LightParameters light)
{
    float3 L = light.Position - worldPosition;
    const float dSq = dot(L, L);
    float3 color = 0.f;
    
#if NO_LIGHT_ATTENUATION
    if(dSq < light.Range * light.Range)
    {
        const float dRcp = rsqrt(dSq);
        L *= dRcp;
        color = CalculateLighting(N, L, V, light.Color * light.Intensity * 0.2f);
    }
#else
#endif
    return color;
}

float3 Spotlight(float3 N, float3 worldPosition, float3 V, LightParameters light)
{
    float3 L = light.Position - worldPosition;
    const float dSq = dot(L, L);
    float3 color = 0.f;
    
#if NO_LIGHT_ATTENUATION
    if(dSq < light.Range * light.Range)
    {
        const float dRcp = rsqrt(dSq);
        L *= dRcp;
        // only light pixel if it's within cone of penumbra
        const float CosAngleToLight = saturate(dot(-L, light.Direction));
        const float angularAttenuation = float(light.CosPenumbra < CosAngleToLight);
        
        color = CalculateLighting(N, L, V, light.Color * light.Intensity * angularAttenuation * 0.2f);
    }
#else
#endif
    return color;
}


uint GetGridIndex(float2 posXY, float viewWidth)
{
    const uint2 pos = uint2(posXY);
    const uint tileX = ceil(GlobalData.ViewWidth / TILE_SIZE);
    return (pos.x / TILE_SIZE) + (tileX * (pos.y / TILE_SIZE));
}

VertexOut TestShaderVS(in uint VertexIdx : SV_VertexID)
{
    // NOTE: when transforming position w = 1, where as for vectors w = 0. 
    //       This is done to ignore translations for vectors, since they only have direction.
    VertexOut vsOut;
    
    float4 position = float4(VertexPositions[VertexIdx], 1.f); // we get VertexIdx from render() function
    float4 worldPosition = mul(PerObjectBuffer.World, position);
    
    // (normal and texture bits set to 1)
#if ELEMENTS_TYPE == ELementsTypeStaticNormal
    VertexElement element = Elements[VertexIdx];
    float2 nXY = element.Normal * InvIntervals - 1.f;
    uint signs = (element.ColorTSign >> 24) & 0xff;
    float nSign = float(signs & 0x02) - 1;

    // normals are packed using math::pack_unit_float<16>(f32 f) function, so similar to the math::unpack_to_unit_float<16>(u32 i)
    float3 normal = float3(nXY.x, nXY.y, sqrt(saturate(1.f - dot(nXY, nXY))) * nSign);
    
    vsOut.HomogenousPosition = mul(PerObjectBuffer.WorldViewProjection, position); // alternatively you can multiply worldPosition by ViewProjection 
    vsOut.WorldPosition = worldPosition.xyz;
    vsOut.WorldNormal = mul(float4(normal, 0.f), PerObjectBuffer.InvWorld).xyz;
    vsOut.WorldTangent = 0.f;
    vsOut.UV = 0.f;
#elif ELEMENTS_TYPE == ELementsTypeStaticNormalTexture
    VertexElement element = Elements[VertexIdx];
    float2 nXY = element.Normal * InvIntervals - 1.f;
    uint signs = (element.ColorTSign >> 24) & 0xff;
    float nSign = float(signs & 0x02) - 1;

    // normals are packed using math::pack_unit_float<16>(f32 f) function, so similar to the math::unpack_to_unit_float<16>(u32 i)
    float3 normal = float3(nXY.x, nXY.y, sqrt(saturate(1.f - dot(nXY, nXY))) * nSign);
    
    vsOut.HomogenousPosition = mul(PerObjectBuffer.WorldViewProjection, position); // alternatively you can multiply worldPosition by ViewProjection 
    vsOut.WorldPosition = worldPosition.xyz;
    vsOut.WorldNormal = mul(float4(normal, 0.f), PerObjectBuffer.InvWorld).xyz;
    vsOut.WorldTangent = 0.f;
    vsOut.UV = 0.f;
#else
#undef ELEMENTS_TYPE
    vsOut.HomogenousPosition = mul(PerObjectBuffer.WorldViewProjection, position); // alternatively you can multiply worldPosition by ViewProjection 
    vsOut.WorldPosition = worldPosition.xyz;
    vsOut.WorldNormal = 0.f;
    vsOut.WorldTangent = 0.f;
    vsOut.UV = 0.f;
#endif
    
    return vsOut;
}

[earlydepthstencil]
PixelOut TestShaderPS(in VertexOut psIn)
{
    PixelOut psOut;
    
    float3 normal = normalize(psIn.WorldNormal); // interpolated value, it's possible it has non-unit length => normalize
    float3 viewDir = normalize(GlobalData.CameraPosition - psIn.WorldPosition);
    
    float3 color = 0;
    
    uint i = 0;
    for (i = 0; i < GlobalData.NumDirectionalLights; ++i)
    {
        // calculate contribution of each directional light to this pixel
        DirectionalLightParameters light = DirectionalLights[i];
        
        float3 lightDirection = light.Direction;
        if (abs(lightDirection.z - 1.f) < 0.001f)
        {
            lightDirection = GlobalData.CameraDirection; // light object from whenever camera is.
        }
        
        color += 0.1f * CalculateLighting(normal, -lightDirection, viewDir, light.Color * light.Intensity);
    }

    const uint gridIndex = GetGridIndex(psIn.HomogenousPosition.xy, GlobalData.ViewWidth);
    uint lightStartIndex = LightGrid[gridIndex].x;
    const uint lightCount = LightGrid[gridIndex].y;
    
    for (i = 0; i < lightCount; ++i)
    {
        const uint lightIndex = LightIndexList[lightStartIndex + i];
        LightParameters light = CullableLights[lightIndex];
        
        if (light.Type == LIGHT_TYPE_POINT_LIGHT)
        {
            color += PointLight(normal, psIn.WorldPosition, viewDir, light);
        }
        else if (light.Type == LIGHT_TYPE_SPOT_LIGHT)
        {
            color += Spotlight(normal, psIn.WorldPosition, viewDir, light);
        }
    }
    
    float3 ambient = 0 / 255.f;
    psOut.Color = saturate(float4(color + ambient, 1.f)); 
    
    // psOut.Color = float4(psIn.WorldNormal, 1.f);
    return psOut;
}