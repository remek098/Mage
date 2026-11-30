#if !defined(MAGE_COMMON_HLSLI) && !defined(__cplusplus)
#error Do not include this header directly in shader files. Only include this file via Common.hlsli.
#endif // MAGE_COMMON_HLSLI

// Compute a plane from 3 noncollinear points that form a triangle.
// This equation assumes a right-handed (counter-clockwise winding order)
// coordinate system to determine the direction of the plane normal.
// Swap v0 and v2 if you would like to use left-handed winding order.
Plane ComputePlane(float3 p0, float3 p1, float3 p2)
{
    Plane plane;

    // the cross product of these 2 vectors is another vector that's orthogonal to the plane of the original vectors.
    const float3 v0 = p1 - p0;
    const float3 v2 = p2 - p0;
    
    plane.Normal = normalize(cross(v0, v2));
    plane.Distance = dot(plane.Normal, p0);
    
    return plane;
}

// transforms the point in homogeneous clip space to view space
float4 ClipToView(float4 clip, float4x4 inverseProjection)
{
    // view space position
    float4 view = mul(inverseProjection, clip);
    // perspective (un)projection -> undoing perspective devide.
    view /= view.w;
    return view;
}

float4 ScreenToView(float4 screen, float2 invViewDimensions, float4x4 inverseProjection)
{
    // convert to normalized texture coordinates.
    float2 texCoord = screen.xy * invViewDimensions;
    
    // convert to clip space (simple mapping of texCoords that are between [0, 1] to clip space coords that are between [-1, 1] for x and y.
    // NOTE: notice we have to flip direction of y coordinate.
    float4 clip = float4(float2(texCoord.x, 1.f - texCoord.y) * 2.f - 1.f, screen.z, screen.w);
    
    return ClipToView(clip, inverseProjection);
}