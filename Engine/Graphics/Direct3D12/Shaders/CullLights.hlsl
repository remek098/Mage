#include "Common.hlsli"

// NOTE: this constant is larger than max_lights_per_tile defined in light culling module
//       (defined to be 256 in D3D12LightCulling.cpp)
//       This is because 256 is the maximum for the 'avarage' number of lights per tile, whereas
//       this contant is the maximum lights per tile.
static const uint MaxLightsPerGroup = 1024;

groupshared uint _minDepthVS; // tile's minimum depth in view-space.
groupshared uint _maxDepthVS; // tile's maximum depth in view-space.
groupshared uint _lightCount; // number of lights that affect pixels in this tile.
groupshared uint _lightIndexStartOffset; // offset in the global light index list where we copy _lightIndexList.
groupshared uint _lightIndexList[MaxLightsPerGroup]; // indices of lights that affect this tile.


ConstantBuffer<GlobalShaderData>               GlobalData               : register(b0, space0);
ConstantBuffer<LightCullingDispatchParameters> ShaderParams             : register(b1, space0);
StructuredBuffer<Frustum>                      Frustums                 : register(t0, space0);
StructuredBuffer<LightCullingLightInfo>        Lights                   : register(t1, space0);

// NOTE: skipping u2 because later on we will add lights that also affect transparent objects.
RWStructuredBuffer<uint>                       LightIndexCounter        : register(u0, space0);
RWStructuredBuffer<uint2>                      LightGrid_Opaque         : register(u1, space0);
RWStructuredBuffer<uint2>                      LightIndexList_Opaque    : register(u3, space0);


// Implementation of light culling shader is based on
// "Forward vs Deferred vs Forward+ Rendering with DirectX 11" available at
// https://www.3dgep.com/forward-plus/#light-culling
//
// A thread group represents one tile/frustum
// Each thread is pixel/worker within a tile which will do an intersection testing for a same frustum as the other thread.
// 
// We have 3 buffers:
// 1) Light list (culling info) with light position, direction, range, etc. (data needed for intersection testing)
// 2) Light Index List (uint) contains light indices of the light that affect each tile.
//    This buffer can be used in Pixel Shader to index into the light buffer and use only the lights that affect the tile where the pixel resides.
//    However when using only this buffer we don't know where a tile begins and how many light indices it has.
// 3) Light Grid (uint2)
//    Represents the grid that contains this information. Has same dimensions as Grid Frustums buffer since it has entry for each tile.
//    First value contains offset within light index list
//    Second value is the number of lights (indices) per tile.

/*
Light culling shader steps (per thread group):
1) Initialize groupshared data (can be accessed by the threads from the same thread group)
2) Determine min/max depth of the frustum
3) Test all lights against the frustum
4) Update light grid (start offset, light count)
5) Update light index list (light indices)
*/

//
// NOTE: TILE_SIZE is defined by engine at compile-time.
[numthreads(TILE_SIZE, TILE_SIZE, 1)] void
CullLightsCS(ComputeShaderInput csIn) {
    // Clear global light index counter once per dispatch before any group increments it.
    if (csIn.DispatchThreadID.x == 0 && csIn.DispatchThreadID.y == 0) {
        LightIndexCounter[0] = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    
    // INTIALIZATION SECTION
    if(csIn.GroupIndex == 0) // only the first thread in the group needs to initialize groupshared memory
    {
        _minDepthVS = 0x7f7fffff; // FLT_MAX as uint   
        _maxDepthVS = 0;
        _lightCount = 0;
    }
    
    uint i = 0, index = 0; // reusable index variables.
    
    // DEPTH MIN/MAX SECTION
    GroupMemoryBarrierWithGroupSync();

    // const float depth = Texture2D<float>(ResourceDescriptorHeap[ShaderParams.DepthBufferSrvIndex])[csIn.DispatchThreadID.xy].r;
    Texture2D<float> depthBuffer = ResourceDescriptorHeap[ShaderParams.DepthBufferSrvIndex];
    const float depth = depthBuffer[csIn.DispatchThreadID.xy].r; // value between [0, 1]
    const float depthVS = ClipToView(float4(0.f, 0.f, depth, 1.f), GlobalData.InvProjection).z; // between near plane and far plane of camera frustum (in world units)
    // we use right-handed system, view space depth value is therefore negative, which makes min/max comparisons a bit counterintuitive.
    // negate depth because of what's mentioned above
    const uint z = asuint(-depthVS);
    
    // reversed depth, so depth == 0 is mapped to far-plane
    if(depth != 0) {
        // these functions only take uint values, so therefore we had to cast z to uint.
        // It "just so happens" that float values happen to have the same order in integer bit representation
        InterlockedMin(_minDepthVS, z); // this way we prevent race conditions.
        InterlockedMax(_maxDepthVS, z);
    }
    
    // LIGHT CULLING SECTION
    GroupMemoryBarrierWithGroupSync();
    
    // remember that each thread group represents a tile. Unlike GridFrustums CS where each thread represented a tile.
    const uint gridIndex = csIn.GroupID.x + (csIn.GroupID.y * ShaderParams.NumThreadGroups.x);
    const Frustum frustum = Frustums[gridIndex];
    // negate view-space min/max again.
    const float minDepthVS = -asfloat(_minDepthVS);
    const float maxDepthVS = -asfloat(_maxDepthVS);
    
    // starting from csIn.GroupIndex because each thread within the group will test a light.
    for(i = csIn.GroupIndex; i < ShaderParams.NumLights; i += TILE_SIZE * TILE_SIZE) {
        const LightCullingLightInfo light = Lights[i];
        // w=1 when transforming point position.
        const float3 lightPositionVS = mul(GlobalData.View, float4(light.Position, 1.f)).xyz;
        
        if(light.Type == LIGHT_TYPE_POINT_LIGHT) {
            Sphere sphere = { lightPositionVS, light.Range };
            if(SphereInsideFrustum(sphere, frustum, minDepthVS, maxDepthVS)) {
                InterlockedAdd(_lightCount, 1, index); // writes _lightCount's previous value into index
                // and that's where we need to write light index into our groupshared list. Ofc only done if we still have room in this array.
                if(index < MaxLightsPerGroup) _lightIndexList[index] = i;
            }
        }
        else if(light.Type == LIGHT_TYPE_SPOT_LIGHT) {
            // w=0 when transforming vectors.
            const float3 lightDirectionVS = mul(GlobalData.View, float4(light.Direction, 0.f)).xyz;
            const Cone cone = {lightPositionVS, light.Range, lightDirectionVS, light.ConeRadius};
            
            if(ConeInsideFrustum(cone, frustum, minDepthVS, maxDepthVS)) {
                InterlockedAdd(_lightCount, 1, index);
                if(index < MaxLightsPerGroup) _lightIndexList[index] = i;
            }
        }
    }
    // by now we should end up with list of light indices and a light count.

    // UPDATE LIGHT GRID SECTION
    GroupMemoryBarrierWithGroupSync();
    
    const uint lightCount = min(_lightCount, MaxLightsPerGroup);
    if(csIn.GroupIndex == 0) {
        // NOTE: we still kept incrementing _lightCount even when array was full.
        // use single thread (==0) to increase the global light count by the number of lights in this tile.
        // effectively giving us the offset within global light index buffer which we can use as the start offset to write the light indices.
        InterlockedAdd(LightIndexCounter[0], lightCount, _lightIndexStartOffset);
        LightGrid_Opaque[gridIndex] = uint2(_lightIndexStartOffset, lightCount);
    }

    // UPDATE LIGHT INDEX LIST SECTION
    GroupMemoryBarrierWithGroupSync();
    for (i = csIn.GroupIndex; i < lightCount; i += TILE_SIZE * TILE_SIZE)
    {
        LightIndexList_Opaque[_lightIndexStartOffset + i] = _lightIndexList[i];
    }
}