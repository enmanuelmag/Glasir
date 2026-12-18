# Third-party source in this repo

Only files whose licences allow it are kept here, each with its
licence. Files are unmodified unless noted in the table. Glasir downloads
binaries on the user's PC (see `docs/PLAN.md` and `THIRD-PARTY-NOTICES.md`).

| Folder | What | Version / source | Licence |
|---|---|---|---|
| `reshade/include/` | ReShade add-on API headers | crosire/reshade tag `v6.8.0` (commit `18deaa52de0c`), `include/` | BSD-3-Clause, `reshade/LICENSE.md` |
| `mpv/include/mpv/` | mpv client API header (`client.h`) | mpv-player/mpv tag `v0.41.0` (commit `2c219aa822df`), `include/mpv/client.h` | ISC, text at the top of the file |
| `imgui/` | Dear ImGui: core, DX11, DX12 and Win32 backends (the in-game menu, the launcher; DX12: the native engine's menu) | ocornut/imgui tag `v1.92.5` (commit `6d910d5487d1`), the root sources and `backends/imgui_impl_{dx11,dx12,win32}` | MIT, `imgui/LICENSE.txt` |
| `artcnn/` | ArtCNN `C4F16` mpv shader (`video.scaling = cnn`), installed to `engine\portable_config\shaders` | Artoriuz/ArtCNN tag `v1.6.2` (commit `f606e1f0ba7e`), `GLSL/ArtCNN_C4F16.glsl`, `LICENSE` | MIT, `artcnn/LICENSE` |
| `anime4k/` | Anime4K v4 mpv shaders, mode A (`video.scaling = anime4k`), installed to `engine\portable_config\shaders` | bloc97/Anime4K tag `v4.0.1` (commit `4029bf701eca`), `glsl/Restore/` and `glsl/Upscale/`, `LICENSE` | MIT, `anime4k/LICENSE` (the two AutoDownscalePre files: the Unlicense, text at their top) |
| `fxaa/` | FXAA 3.11 Quality shader for the native renderer | NVIDIA Graphics Samples SDK v3.00, [FXAA3_11.h](https://github.com/lyntel/GraphicsSamples/blob/3d30817ebeeade64fe6a4fc3aa1fe4265c29b6fd/samples/es3-kepler/FXAA/FXAA3_11.h), with an SPDX tag and normalized whitespace | BSD-3-Clause, notice in the header |
| `smaa/` | SMAA 1x shader and area and search textures | [iryoku/smaa at 71c806a838bd](https://github.com/iryoku/smaa/tree/71c806a838bdd7d517df19192a20f0c61b3ca29d), `SMAA.hlsl` and `Textures/*.h` | MIT, `smaa/LICENSE.txt` |

The SMAA files use normalized whitespace and SPDX tags in the code. The
shader binds the D3D12 static samplers explicitly and writes zero at
non-edges instead of discarding pixels, so previous edges cannot persist.

## SHA-256

```
5455c20b2d1b4e9088a23679aa937ce69bdf62ab549c44944bd9a4d75c7fef20  smaa/AreaTex.h
6088dabb2126729ddb2355b179ce0598e7c246406677b30395f22220695d69fe  smaa/LICENSE.txt
54f616589151411cab64f5189734c9c41137f87b571f4b9b3dbe8ae8b52ef947  smaa/SearchTex.h
e7896dec4d3a96b88f95ef5130715b664c34ef0a74c895d00cb6e8d0c8fe0426  smaa/SMAA.hlsl
1fc5ddd40c27a9f09e35b4098600e840a7c215e6c9c7d91ee9539de40268c917  fxaa/FXAA3_11.h
cf3cd150920ea310b4b1e2e4f11ab8d7221a9fc18755f4891a026563311b524c  reshade/include/reshade.hpp
8d83ec8a620c48da7a20d975bd27b3345b24d3f0d5b78ae4c4fe633d61b804eb  reshade/include/reshade_api.hpp
a716c44b6fbb064dbbb0826687728f21aa71ed45e13564e4dc1cdf36da5bdfa0  reshade/include/reshade_api_device.hpp
68caa17fef712043e810ab88770c15af009aa3c7693e5c115ddc324f2d0809a7  reshade/include/reshade_api_format.hpp
5bda8e07260c2c60f0fd18a78b11782aed8f69e5d24b5757874614caafdf416f  reshade/include/reshade_api_pipeline.hpp
32cdafe6d783813f3ac72ad43e426638d8d0fef56bcb558fad218a14cfb75ee3  reshade/include/reshade_api_resource.hpp
2717f56e2bd89af6d708c9c316353d6581c5a41d4526629fadba51d13be57a89  reshade/include/reshade_events.hpp
ed914b12fbc41ed038287b0163c0bc934772afcff2c22392044c6008adc5ae79  reshade/include/reshade_overlay.hpp
237ded5b8344f820113efab1e65e91e1f159d9202c5b4856606a0590d3ffdab0  reshade/LICENSE.md
3c073236a09cb456c6e80587d5523c8771c32fb22ca014e0f99cc3d43905b75c  mpv/include/mpv/client.h
c80c5789748d955c4a650562baa0d750494e2c7128c2ca66aaebe2e3c4e198bf  imgui/LICENSE.txt
6e5687893594ebfaf8569280cfea83d025904a8a4e23bec073086f6c5bc8f7fb  imgui/imconfig.h
86f0fe3e1ebb1f74d1594f01d5b30c14d0ac096caf27f09903174bca800cc8e1  imgui/imgui.cpp
768cf03c079e1ce198d207c7a3cfbcf2bdebe84d930829f73e09ae340daa265a  imgui/imgui.h
2aa2312c2e1aa1eee51a8d86322ce1a7d640ff79e3a63598ce329f0e5e74cc17  imgui/imgui_draw.cpp
cdc85290bed18d70b2875aa12dbc4b58e6c4f8fac37e44cb7889ccd002cb4f91  imgui/imgui_internal.h
c39e859e844406098dbc5e1387fcdac328878ad1f9360aa44677374e5e2806fd  imgui/imgui_tables.cpp
1a97693653262484ebc16ef18449cbbf5fe1291e0574f11288ac6013ae44b7f8  imgui/imgui_widgets.cpp
2efa3d5f7d003c19743b15155dad9f46d9f9fc783a18893d703b431d3c990972  imgui/imstb_rectpack.h
a985f5fa0ed97353d493b497961e9eef52082edcd045cf6954b69990ec9d0741  imgui/imstb_textedit.h
88f0a25e27f5eefd6ec50c42fc5fe3026aa8170603efa08aa18d622db8660923  imgui/imstb_truetype.h
b167fc1d43362fae5f4b6fe392b2a692dfd747cff76e1596ee1acba52c5538b7  imgui/backends/imgui_impl_dx11.cpp
2f8c0eeff769d7829f8293e5e404743d91bd78d9336877961bc627d3a2831bb6  imgui/backends/imgui_impl_dx11.h
723d9ba7286683707bbf47a615ababb71be635be77d7e3da24d4d34785364067  imgui/backends/imgui_impl_dx12.cpp
886a1286f79f3eb85fe1b766091dbda3115979f70411bde3ae0f0053dafc0af1  imgui/backends/imgui_impl_dx12.h
d01d3bc361682aad99f79d59fccdbf03d325b2b3e124d93dfd63168d362adf2c  imgui/backends/imgui_impl_win32.cpp
7e720e7fc54e348152cf8b29145f3d291da5e9026176a36d08f5b46563f7f672  imgui/backends/imgui_impl_win32.h
03d0b3d31cb82c898a94a46663021a3e8f02c5a21d69c5cfdf0208de4bfd453e  artcnn/ArtCNN_C4F16.glsl
285055c4b8b8bcb891685ca9cc6047baf25a8c1cf56e8ab2cbcdecaea0437c0b  artcnn/LICENSE
8c58291740146bd766a4d73f132775a797fe80f7d07919b5d767e27a5dc85656  anime4k/Anime4K_AutoDownscalePre_x2.glsl
5af62d8cd844916dc1126613e13bad3beab195787f93a71200b47c6ec78f2e41  anime4k/Anime4K_AutoDownscalePre_x4.glsl
a2a9bf7fbc1d75d09660ca2e701e4d7fb0cf5457b94da47e1825032fa2b3671a  anime4k/Anime4K_Clamp_Highlights.glsl
67ea3ed26539e8de3b7d307688535d2ff17e8d147e11dda0247da7770dbecf41  anime4k/Anime4K_Restore_CNN_M.glsl
716e02098a68f0d648761f2b96b4dd139e1cb09b174bb369fca3aa34328fff7e  anime4k/Anime4K_Upscale_CNN_x2_M.glsl
4c53ec2e287908f7ee7bcb266b0170421626d663576468b7d7dafc62962649a4  anime4k/Anime4K_Upscale_CNN_x2_S.glsl
5bad448b737378e3d0c977ad0d0521fa37ad279a7e76ea9a31d9257eeb6953f5  anime4k/LICENSE
```

To update: download the files from the new upstream tag, replace them here,
update the table and the hashes, and note it in the commit message.
`reshade_overlay.hpp` is for the Dear ImGui version of `imgui/` (it checks),
but its docking branch: only `src/framegen/reshade_ui.cpp` includes it, for
the table of ReShade's functions alone (that file says how). A new ReShade
tag wants the Dear ImGui tag its header names.
