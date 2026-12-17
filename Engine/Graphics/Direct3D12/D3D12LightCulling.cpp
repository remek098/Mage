#include "D3D12LightCulling.h"

#include "D3D12Core.h"
#include "Shaders/SharedTypes.h"
#include "D3D12Shaders.h"
#include "D3D12Light.h"
#include "D3D12Camera.h"
#include "D3D12GPass.h"

namespace mage::gfx::d3d12::light_culling {

namespace {
// Shaders/GridFrustums.hlsl compute shader needs 3 params
struct light_culling_root_parameter {
    enum parameter : u32 {
        global_shader_data,
        constants,
        frustums_out_or_index_counter,
        frustums_in,
        culling_info,
        light_grid_opaque,
        light_index_list_opaque,

        count
    };
};

struct culling_parameters {
    d3d12_buffer                         frustums;
    d3d12_buffer                         light_grid_and_index_list;
    uav_clerable_buffer                    light_index_counter;
    hlsl::LightCullingDispatchParameters grid_frustums_dispatch_params{};
    hlsl::LightCullingDispatchParameters light_culling_dispatch_params{};
    u32                                  frustum_count{ 0 };
    u32                                  view_width{ 0 };
    u32                                  view_height{ 0 };
    f32                                  camera_fov{ 0.f };
    D3D12_GPU_VIRTUAL_ADDRESS            light_index_list_opaque_buffer{ 0 };

    /*
    For the scenes that don't have cullable lights, such as outdoors scenes with the sun as the only directional light.
    Compute shader is ran once, which will set count per tile to 0 in the light grid.
    Then we can skip light culling for as long as there are no cullable lights in the scene.

    NOTE: initializing has_lights to 'true' so that the culling shader is run at least once in order to clear the
    buffer.
    */
    bool has_lights{ true };
};

struct light_culler {
    culling_parameters cullers[frame_buffer_count]{};
};

constexpr u32        max_lights_per_tile{ 256 };

ID3D12RootSignature *light_culling_root_signature{ nullptr };
ID3D12PipelineState *grid_furstum_pso{ nullptr };
ID3D12PipelineState *light_culling_pso{ nullptr };
// this list is expanded every single time we add a new render surface.
utl::free_list<light_culler> light_cullers;

bool
create_root_signatures() {
    assert(!light_culling_root_signature);
    using param = light_culling_root_parameter;
    d3dx::d3d12_root_parameter parameters[param::count]{};
    // look at GridFrustums.hlsl to match register numbers
    parameters[param::global_shader_data].as_cbv(D3D12_SHADER_VISIBILITY_ALL, 0);
    parameters[param::constants].as_cbv(D3D12_SHADER_VISIBILITY_ALL, 1);
    parameters[param::frustums_out_or_index_counter].as_uav(D3D12_SHADER_VISIBILITY_ALL, 0);

    // look at Shaders/CullLights.hlsl to match register numbers
    parameters[param::frustums_in].as_srv(D3D12_SHADER_VISIBILITY_ALL, 0);
    parameters[param::culling_info].as_srv(D3D12_SHADER_VISIBILITY_ALL, 1);
    parameters[param::light_grid_opaque].as_uav(D3D12_SHADER_VISIBILITY_ALL, 1);
    parameters[param::light_index_list_opaque].as_uav(D3D12_SHADER_VISIBILITY_ALL, 3);

    light_culling_root_signature = d3dx::d3d12_root_signature_desc{ &parameters[0], _countof(parameters) }.create();
    NAME_D3D12_OBJECT(light_culling_root_signature, L"Light Culling Root Signature");

    return light_culling_root_signature != nullptr;
}

bool
create_psos() {
    {
        assert(!grid_furstum_pso);
        struct {
            d3dx::d3d12_pipeline_state_subobject_root_signature root_signature{ light_culling_root_signature };
            d3dx::d3d12_pipeline_state_subobject_cs             cs{ shaders::get_engine_shader(
                shaders::engine_shader::grid_frustum_cs) };
        } stream;

        grid_furstum_pso = d3dx::create_pipeline_state(&stream, sizeof(stream));
        NAME_D3D12_OBJECT(grid_furstum_pso, L"Grid Frustums PSO");
    }
    {
        assert(!light_culling_pso);
        struct {
            d3dx::d3d12_pipeline_state_subobject_root_signature root_signature{ light_culling_root_signature };
            d3dx::d3d12_pipeline_state_subobject_cs             cs{ shaders::get_engine_shader(
                shaders::engine_shader::light_culling_cs) };
        } stream;

        light_culling_pso = d3dx::create_pipeline_state(&stream, sizeof(stream));
        NAME_D3D12_OBJECT(light_culling_pso, L"Light Culling PSO");
    }
    return grid_furstum_pso != nullptr && light_culling_pso != nullptr;
}

void
resize_buffers(culling_parameters& culler) {
    const u32 frustum_count{ culler.frustum_count };
    const u32 frustum_buffer_size{ sizeof(hlsl::Frustum) * frustum_count };
    // this size is aligned up to 16 because we're putting a multiple buffers in the same resource.
    // each tile in a light grid buffer contains 2 uints and we have as many tiles as we have frustums.
    const u32 light_grid_buffer_size{ (u32)math::align_size_up<sizeof(math::vec4)>(sizeof(math::u32vec2) * frustum_count) };
    const u32 light_index_buffer_size{ (u32)math::align_size_up<sizeof(math::vec4)>(sizeof(u32) * max_lights_per_tile * frustum_count) };
    const u32 light_grid_and_index_list_buffer_size{ light_grid_buffer_size + light_index_buffer_size };

    d3d12_buffer_init_info info{};
    info.alignment = sizeof(math::vec4);
    info.flags     = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS; // so that compute shader can write to this buffer.

    if (frustum_buffer_size > culler.frustums.size()) {
        info.size = frustum_buffer_size;
        culler.frustums =
            d3d12_buffer{ info, false }; // not CPU-accessible, because it will be accessed and written to by GPU.
        NAME_D3D12_OBJECT_INDEXED(culler.frustums.buffer(), frustum_count, L"Light Grid Frustums Buffer - count");
    }

    if (light_grid_and_index_list_buffer_size > culler.light_grid_and_index_list.size()) {
        info.size = light_grid_and_index_list_buffer_size;
        culler.light_grid_and_index_list = d3d12_buffer{ info, false };

        const D3D12_GPU_VIRTUAL_ADDRESS light_grid_opaque_buffer{ culler.light_grid_and_index_list.gpu_address() };
        culler.light_index_list_opaque_buffer = light_grid_opaque_buffer + light_grid_buffer_size;
        NAME_D3D12_OBJECT_INDEXED(
            culler.light_grid_and_index_list.buffer(), light_grid_and_index_list_buffer_size, L"Light Grid and Index List Buffer - size");

        // we need to create this only once, because it always has the same size.
        if (!culler.light_index_counter.buffer()) {
            // internal d3d12_buffer (_buffer) is aligned up to 16 bytes in case of uav_clerable_buffer.
            info = uav_clerable_buffer::get_default_init_info(1);
            culler.light_index_counter = uav_clerable_buffer{ info };
            NAME_D3D12_OBJECT_INDEXED(culler.light_index_counter.buffer(), core::get_current_frame_index(), L"Light Index Counter Buffer");
        }
    }
}

void
resize(culling_parameters& culler) {
    constexpr u32 tile_size{ light_culling_tile_size };
    assert(culler.view_width >= tile_size && culler.view_height >= tile_size);
    // number of frustum rows and columns
    const math::u32vec2 tile_count{
        (u32)math::align_size_up<tile_size>(culler.view_width) / tile_size,
        (u32)math::align_size_up<tile_size>(culler.view_height) / tile_size,
    };

    culler.frustum_count = tile_count.x * tile_count.y;

    // Dispatch parameters for grid frustums
    {
        hlsl::LightCullingDispatchParameters& params{ culler.grid_frustums_dispatch_params };
        params.NumThreads        = tile_count; // 1 thread will calculate 1 frustum
        params.NumThreadGroups.x = (u32)math::align_size_up<tile_size>(tile_count.x) / tile_size;
        params.NumThreadGroups.y = (u32)math::align_size_up<tile_size>(tile_count.y) / tile_size;
    }

    // Dispatch parameters for light culling
    {
        hlsl::LightCullingDispatchParameters& params{ culler.light_culling_dispatch_params };
        params.NumThreads.x    = tile_count.x * tile_size;
        params.NumThreads.y    = tile_count.y * tile_size;
        params.NumThreadGroups = tile_count;
    }

    resize_buffers(culler);
}

void
calculate_grid_frustums(culling_parameters&                 culler,
                        id3d12_graphics_command_list *const cmd_list,
                        const d3d12_frame_info&             frame_info,
                        d3dx::d3d12_resource_barrier&       barriers) {
    constant_buffer& cbuffer{ core::cbuffer() }; // global cbuffer for current frame index
    // allocate chunk from the global cbuffer and copy the dispatch parameters
    hlsl::LightCullingDispatchParameters *const buffer{ cbuffer.allocate<hlsl::LightCullingDispatchParameters>() };
    const hlsl::LightCullingDispatchParameters& params{ culler.grid_frustums_dispatch_params };
    memcpy(buffer, &params, sizeof(hlsl::LightCullingDispatchParameters));

    // make frustums buffer writable
    // TODO: remove pixel_shader_resource flag (it's only there so we can visualize grid frustums.
    barriers.add(culler.frustums.buffer(),
                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    barriers.apply(cmd_list);

    using param = light_culling_root_parameter;
    cmd_list->SetComputeRootSignature(light_culling_root_signature);
    cmd_list->SetPipelineState(grid_furstum_pso);
    cmd_list->SetComputeRootConstantBufferView(param::global_shader_data, frame_info.global_shader_data);
    // the address for dispatch parameters is calculated by gpu_address() function, since they have been copied to
    // buffer via earlier trick
    cmd_list->SetComputeRootConstantBufferView(param::constants, cbuffer.gpu_address(buffer));
    cmd_list->SetComputeRootUnorderedAccessView(param::frustums_out_or_index_counter, culler.frustums.gpu_address());
    cmd_list->Dispatch(params.NumThreadGroups.x, params.NumThreadGroups.y, 1);

    // make frustums buffer readable
    // NOTE: cull_lights() will apply this transition.
    // TODO: remove pixel_shader_resource flag (it's only there so we can visualize grid frustums.
    barriers.add(culler.frustums.buffer(),
                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void _declspec(noinline)
resize_and_calculate_grid_frustums(culling_parameters&                 culler,
                                   id3d12_graphics_command_list *const cmd_list,
                                   const d3d12_frame_info&             frame_info,
                                   d3dx::d3d12_resource_barrier&       barriers) {
    culler.camera_fov  = frame_info.camera->field_of_view();
    culler.view_width  = frame_info.surface_width;
    culler.view_height = frame_info.surface_height;

    resize(culler);
    calculate_grid_frustums(culler, cmd_list, frame_info, barriers);
}
} // anonymous namespace

bool
initialize() {
    return create_root_signatures() && create_psos() && light::initialize();
}

void
shutdown() {
    light::shutdown();

    assert(light_culling_root_signature && grid_furstum_pso && light_culling_pso);
    core::deferred_release(light_culling_root_signature);
    core::deferred_release(grid_furstum_pso);
    core::deferred_release(light_culling_pso);
}

id::id_type
add_culler() {
    return light_cullers.add();
}

void
remove_culler(id::id_type id) {
    assert(id::is_valid(id));
    light_cullers.remove(id);
}

void
cull_lights(id3d12_graphics_command_list *const cmd_list,
            const d3d12_frame_info&             frame_info,
            d3dx::d3d12_resource_barrier&       barriers) {
    const id::id_type id{ frame_info.light_culling_id };
    assert(id::is_valid(id));
    culling_parameters& culler{ light_cullers[id].cullers[frame_info.frame_index] };

    // clang-format off
    if (frame_info.surface_width != culler.view_width
        || frame_info.surface_height != culler.view_height
        || !math::is_equal(frame_info.camera->field_of_view(), culler.camera_fov)) {
        // clang-format on
        resize_and_calculate_grid_frustums(culler, cmd_list, frame_info, barriers);
    }

    hlsl::LightCullingDispatchParameters& params{ culler.light_culling_dispatch_params };
    params.NumLights = light::cullable_light_count(frame_info.info->light_set_key);
    params.DepthBufferSrvIndex = gpass::depth_buffer().srv().index;

    // NOTE: we update culler.has_lights after this statement, so the light culling shader 
    //       will run once to clear the buffes when there're no lights.
    if (!params.NumLights && !culler.has_lights) return;

    culler.has_lights = params.NumLights > 0;

    // copy dispatch parameters to global cbuffer
    constant_buffer& cbuffer{ core::cbuffer() };
    hlsl::LightCullingDispatchParameters *const buffer{ cbuffer.allocate<hlsl::LightCullingDispatchParameters>() };
    memcpy(buffer, &params, sizeof(hlsl::LightCullingDispatchParameters));

    // make light grid and light index buffers writable.
    barriers.add(culler.light_grid_and_index_list.buffer(), 
                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    barriers.apply(cmd_list); // instantly applied becuase we need to run the compute shader right meow

    // const math::u32vec4 clear_value{ 0, 0, 0, 0 };
    // culler.light_index_counter.clear_uav(cmd_list, &clear_value.x);

    cmd_list->SetComputeRootSignature(light_culling_root_signature);
    cmd_list->SetPipelineState(light_culling_pso);
    // root signature already binds it properly through pso. Now we need to deliver that data for compute shader
    using param = light_culling_root_parameter;
    // NOTE: we use the same slot to set the light index counter for light culling shader that was used in grid frustums shader. 
    //      (during calculate_grid_frustums() function)
    //      has to match root signatures set during create_root_signatures() function. 
    cmd_list->SetComputeRootConstantBufferView(param::global_shader_data, frame_info.global_shader_data);
    cmd_list->SetComputeRootConstantBufferView(param::constants, cbuffer.gpu_address(buffer));
    cmd_list->SetComputeRootUnorderedAccessView(param::frustums_out_or_index_counter, culler.light_index_counter.gpu_address());
    cmd_list->SetComputeRootShaderResourceView(param::frustums_in, culler.frustums.gpu_address());
    cmd_list->SetComputeRootShaderResourceView(param::culling_info, light::culling_info_buffer(frame_info.frame_index));
    cmd_list->SetComputeRootUnorderedAccessView(param::light_grid_opaque, culler.light_grid_and_index_list.gpu_address());
    cmd_list->SetComputeRootUnorderedAccessView(param::light_index_list_opaque, culler.light_index_list_opaque_buffer);

    cmd_list->Dispatch(params.NumThreadGroups.x, params.NumThreadGroups.y, 1);

    // make light grid and light index buffers readable.
    // NOTE: this transition barrier will be applied by the caller of this function. (i.e. D3D12Core module during render_surface())
    barriers.add(culler.light_grid_and_index_list.buffer(),
                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

// TODO: temporary for visualizing light culling. Remove later.
D3D12_GPU_VIRTUAL_ADDRESS
frustums(id::id_type light_culling_id, u32 frame_index) {
    assert(frame_index < frame_buffer_count && id::is_valid(light_culling_id));
    return light_cullers[light_culling_id].cullers[frame_index].frustums.gpu_address();
}

D3D12_GPU_VIRTUAL_ADDRESS
light_grid_opaque(id::id_type light_culling_id, u32 frame_index) {
    assert(frame_index < frame_buffer_count && id::is_valid(light_culling_id));
    return light_cullers[light_culling_id].cullers[frame_index].light_grid_and_index_list.gpu_address();
}

D3D12_GPU_VIRTUAL_ADDRESS
light_index_list_opaque(id::id_type light_culling_id, u32 frame_index) {
    assert(frame_index < frame_buffer_count && id::is_valid(light_culling_id));
    return light_cullers[light_culling_id].cullers[frame_index].light_index_list_opaque_buffer;
}

} // namespace mage::gfx::d3d12::light_culling