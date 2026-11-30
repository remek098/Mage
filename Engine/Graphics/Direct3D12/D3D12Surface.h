#pragma once
#include "D3D12CommonHeaders.h"

namespace mage::gfx::d3d12 {

    /// <summary>
    /// Our low-level representation of swapchain. Not to be confused with IDXGISwapchain
    /// </summary>
    class d3d12_surface {
    public:
        constexpr static DXGI_FORMAT default_backbuffer_format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        constexpr static u32 buffer_count = 3;

        explicit d3d12_surface(platform::window window)
                    : _window(window)
        {
            assert(_window.handle());
        }

#if USE_STL_VECTOR
        DISABLE_COPY(d3d12_surface);
        constexpr d3d12_surface(d3d12_surface&& o)
            : _swapchain{ o._swapchain }, _window{ o._window }, _current_backbuffer_index{ o._current_backbuffer_index }
            , _viewport{ o._viewport }, _scissor_rect{ o._scissor_rect }, _allow_tearing{ o._allow_tearing },
              _present_flags{ o._present_flags }, _light_culling_id{ o._light_culling_id }
        {
            for (u32 i = 0; i < buffer_count; ++i) {
                _render_target_data[i].resource = o._render_target_data[i].resource;
                _render_target_data[i].rtv = o._render_target_data[i].rtv;
            }

            o.reset();
        }

        constexpr d3d12_surface& operator=(d3d12_surface&& o) {
            // NOTE: if you ever decided to for whatever reason overload & operator, use std::addressof() instead of &
            assert(this != &o);
            if (this != &o) {
                release();
                move(o);
            }

            return *this;
        }
#else
        DISABLE_COPY_AND_MOVE(d3d12_surface);
#endif // !USE_STL_VECTOR

        ~d3d12_surface() { release(); }

        /// <summary>
        /// 
        /// </summary>
        /// <param name="factory"></param>
        /// <param name="cmd_queue"></param>
        /// <param name="format">Specify in what format will swapchain keep images. (i.e. render-target's format).</param>
        void create_swapchain(IDXGIFactory7* factory, ID3D12CommandQueue* cmd_queue);

        void present() const;
        void resize();

        [[nodiscard]] constexpr u32 width() const { return (u32)_viewport.Width; }
        [[nodiscard]] constexpr u32 height() const { return (u32)_viewport.Height; }
        [[nodiscard]] constexpr ID3D12Resource* backbuffer() const { return _render_target_data[_current_backbuffer_index].resource; }
        [[nodiscard]] constexpr D3D12_CPU_DESCRIPTOR_HANDLE rtv() const { return _render_target_data[_current_backbuffer_index].rtv.cpu; }
        [[nodiscard]] constexpr const D3D12_VIEWPORT& viewport() const { return _viewport; }
        [[nodiscard]] constexpr const D3D12_RECT& scissor_rect() const { return _scissor_rect; }
        [[nodiscard]] constexpr id::id_type light_culling_id() const { return _light_culling_id; }

    private:
        void release();
        void finalize();

#if USE_STL_VECTOR
        constexpr void move(d3d12_surface& o) {
            _swapchain = o._swapchain;
            for (u32 i = 0; i < buffer_count; ++i) {
                _render_target_data[i] = o._render_target_data[i];
            }
            _window = o._window;
            _current_backbuffer_index = o._current_backbuffer_index;
            _allow_tearing = o._allow_tearing;
            _present_flags = o._present_flags;
            _viewport = o._viewport;
            _scissor_rect = o._scissor_rect;
            _light_culling_id = o._light_culling_id;

            o.reset();
        }
        /// <summary>
        /// overwrite every member with some default values without releasing anything.
        /// </summary>
        constexpr void reset() {
            _swapchain = nullptr;
            for (u32 i = 0; i < buffer_count; ++i) {
                _render_target_data[i] = {};
            }
            _window = {};
            _current_backbuffer_index = 0;
            _allow_tearing = 0;
            _present_flags = 0;
            _viewport = {};
            _scissor_rect = {};
            _light_culling_id         = id::invalid_id;
        }
#endif // !USE_STL_VECTOR
    private:
        struct render_target_data {
            ID3D12Resource* resource = nullptr;
            descriptor_handle rtv{};
        };

        // NOTE: when adding a new data member here, don't forget to update the move constructor 
        //       as well as the move() and reset() functions.
        //       This is to ensure correct behaviour when using std::vector (from STL)
        IDXGISwapChain4*            _swapchain = nullptr;
        render_target_data          _render_target_data[buffer_count]{};
        platform::window            _window{};
        mutable u32                 _current_backbuffer_index = 0;
        u32                         _allow_tearing = 0;
        u32                         _present_flags = 0;
        D3D12_VIEWPORT              _viewport{};
        D3D12_RECT                  _scissor_rect{};
        id::id_type                 _light_culling_id{ id::invalid_id };
    }; // class d3d12_surface
}