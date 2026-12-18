# SPDX-License-Identifier: MIT
# The native engine (engine.backend = native): Glasir's own Direct3D 12
# presenter, render thread, scaling, DLSS 5 (NGX, no SDK), frame generation
# (fg_interp on a Direct3D 11 island), menu, sound and IPC, in Glasir.exe
# (native.h); and the NGX relay engine\ngxhost\nvngx.dll (ngx_relay.cpp).

set(_shader_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY "${_shader_dir}")
set(_headers)
# file|profile|entry|variable|header: the picture's conversion and present
# passes, the scaler's (Lanczos, FSR 1's EASU and RCAS, the other sharpeners), and the overlay's
# composite pass as the classic menu has it (src/overlay/composite.hlsl).
# SMAA presets affect only the first two passes. All presets share PSBlend.
set(_smaa_shaders)
foreach(_level IN ITEMS low medium high ultra)
    string(TOUPPER "${_level}" _preset)
    foreach(_pass IN ITEMS Edges Weights)
        string(TOLOWER "${_pass}" _name)
        set(_stem "native_${_name}_${_level}_ps")
        list(APPEND _smaa_shaders "smaa.hlsl|ps_5_0|PS${_pass}|g_${_stem}|${_stem}.h|SMAA_PRESET_${_preset}")
    endforeach()
endforeach()
foreach(_item IN ITEMS
        "present.hlsl|vs_5_0|VSMain|g_native_present_vs|native_present_vs.h"
        "present.hlsl|ps_5_0|PSConvert|g_native_convert_ps|native_convert_ps.h"
        "present.hlsl|ps_5_0|PSPresent|g_native_present_ps|native_present_ps.h"
        "antialiasing.hlsl|ps_5_0|PSFxaa|g_native_fxaa_ps|native_fxaa_ps.h"
        ${_smaa_shaders}
        "temporal_aa.hlsl|ps_5_0|PSTemporalLuma|g_temporal_luma_ps|temporal_luma_ps.h"
        "temporal_aa.hlsl|ps_5_0|PSTemporalCut|g_temporal_cut_ps|temporal_cut_ps.h"
        "temporal_aa.hlsl|ps_5_0|PSTemporalMotion|g_temporal_motion_ps|temporal_motion_ps.h"
        "temporal_aa.hlsl|ps_5_0|PSDlaaVectors|g_dlaa_vectors_ps|dlaa_vectors_ps.h"
        "temporal_aa.hlsl|ps_5_0|PSDlaaDepth|g_dlaa_depth_ps|dlaa_depth_ps.h"
        "temporal_aa.hlsl|ps_5_0|PSDlaaColor|g_dlaa_color_ps|dlaa_color_ps.h"
        "temporal_aa.hlsl|ps_5_0|PSDlaaResolve|g_dlaa_resolve_ps|dlaa_resolve_ps.h"
        "temporal_aa.hlsl|ps_5_0|PSTemporalResolve|g_temporal_resolve_ps|temporal_resolve_ps.h"
        "smaa.hlsl|ps_5_0|PSBlend|g_native_blend_ps|native_blend_ps.h"
        "scale.hlsl|vs_5_0|VSMain|g_native_scale_vs|native_scale_vs.h"
        "scale.hlsl|ps_5_0|PSLanczos|g_native_lanczos_ps|native_lanczos_ps.h"
        "scale.hlsl|ps_5_0|PSEasu|g_native_easu_ps|native_easu_ps.h"
        "scale.hlsl|ps_5_0|PSRcas|g_native_rcas_ps|native_rcas_ps.h"
        "scale.hlsl|ps_5_0|PSNis|g_native_nis_ps|native_nis_ps.h"
        "scale.hlsl|ps_5_0|PSAdaptiveEdge|g_native_adaptive_edge_ps|native_adaptive_edge_ps.h"
        "scale.hlsl|ps_5_0|PSAdaptiveSharpen|g_native_adaptive_ps|native_adaptive_ps.h"
        "scale.hlsl|ps_5_0|PSLumaBilateral|g_native_luma_ps|native_luma_ps.h"
        "scale.hlsl|ps_5_0|PSFineSharp|g_native_finesharp_ps|native_finesharp_ps.h"
        "scale.hlsl|ps_5_0|PSFineRepair|g_native_fine_repair_ps|native_fine_repair_ps.h"
        "dlss5.hlsl|cs_5_0|CSEncode|g_native_dlss5_encode_cs|native_dlss5_encode_cs.h"
        "dlss5.hlsl|cs_5_0|CSResolve|g_native_dlss5_resolve_cs|native_dlss5_resolve_cs.h"
        "dlss5.hlsl|cs_5_0|CSStill|g_native_dlss5_still_cs|native_dlss5_still_cs.h"
        "dlss5.hlsl|cs_5_0|CSLuma|g_native_dlss5_luma_cs|native_dlss5_luma_cs.h"
        "dlss5.hlsl|cs_5_0|CSDown|g_native_dlss5_down_cs|native_dlss5_down_cs.h"
        "dlss5.hlsl|cs_5_0|CSSearch|g_native_dlss5_search_cs|native_dlss5_search_cs.h"
        "dlss5.hlsl|cs_5_0|CSMotion|g_native_dlss5_motion_cs|native_dlss5_motion_cs.h"
        "dlss5.hlsl|cs_5_0|CSMeter|g_native_dlss5_meter_cs|native_dlss5_meter_cs.h"
        "../overlay/composite.hlsl|vs_5_0|VSMain|g_native_composite_vs|native_composite_vs.h"
        "../overlay/composite.hlsl|ps_5_0|PSMain|g_native_composite_ps|native_composite_ps.h")
    string(REPLACE "|" ";" _s "${_item}")
    list(GET _s 0 _file)
    list(GET _s 1 _profile)
    list(GET _s 2 _entry)
    list(GET _s 3 _variable)
    list(GET _s 4 _header)
    get_filename_component(_source "${CMAKE_CURRENT_SOURCE_DIR}/${_file}" ABSOLUTE)
    set(_includes)
    set(_defines)
    if(_file STREQUAL "antialiasing.hlsl")
        list(APPEND _includes "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/fxaa/FXAA3_11.h")
    elseif(_file STREQUAL "smaa.hlsl")
        list(APPEND _includes "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/smaa/SMAA.hlsl")
        if(NOT _entry STREQUAL "PSBlend")
            list(GET _s 5 _define)
            set(_defines /D${_define}=1)
        endif()
    endif()
    add_custom_command(
        OUTPUT "${_shader_dir}/${_header}"
        COMMAND "${GLASIR_FXC}" /nologo /T ${_profile} /E ${_entry} /O3 ${_defines} /Vn ${_variable}
                /Fh "${_shader_dir}/${_header}" "${_source}"
        DEPENDS "${_source}" ${_includes}
        COMMENT "fxc ${_file} ${_entry}"
        VERBATIM)
    list(APPEND _headers "${_shader_dir}/${_header}")
endforeach()
add_custom_target(glasir_native_shaders DEPENDS ${_headers})

add_library(glasir_native STATIC
    d3d11_island.cpp
    dlaa.cpp
    dlss5_stage.cpp
    engine.cpp
    fg_interp_stage.cpp
    frame_capture.cpp
    ipc_server.cpp
    island_scaler.cpp
    native_menu.cpp
    presenter.cpp
    renderer.cpp
    scaler_d3d12.cpp
    test_stage.cpp
    # The screenshot's conversion and files, as the classic menu saves them.
    ../overlay/screenshot.cpp)
glasir_component(glasir_native)
add_dependencies(glasir_native glasir_native_shaders)
target_include_directories(glasir_native
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${_shader_dir}" "${PROJECT_SOURCE_DIR}/src/overlay")
target_link_libraries(glasir_native
    PUBLIC glasir_capture
    PRIVATE glasir_common glasir_audio_engine glasir_imgui_dx12
            # src/framegen/fg_interp.h (MPL-2.0) and its shaders, used as they are.
            glasir_framegen_interp
            advapi32 d3d12 dxgi d3d11 avrt ole32 windowscodecs user32)

# The NGX relay (ngx_relay.cpp says why its file must be named nvngx.dll):
# engine\ngxhost\nvngx.dll, in a folder of its own (NGX's loader looks for
# its core under that name beside the exe).
add_library(glasir_ngx_relay SHARED ngx_relay.cpp)
glasir_component(glasir_ngx_relay)
set_target_properties(glasir_ngx_relay PROPERTIES OUTPUT_NAME nvngx)
add_dependencies(glasir_native glasir_ngx_relay)
install(TARGETS glasir_ngx_relay RUNTIME DESTINATION engine/ngxhost)
