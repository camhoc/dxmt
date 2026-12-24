#pragma once

#include "d3d11_device.hpp"

namespace dxmt {
class MTLD3D11Device;
/* madeira [rottr-backbuffer]: the size of the one swap chain (d3d11_swapchain.cpp); device null = it is gone */
void NoteRottrSwapChain(const void *chain, MTLD3D11Device *device, UINT width, UINT height);
UINT RottrTargetHeight(MTLD3D11Device *device, const D3D11_TEXTURE2D_DESC1 &desc);

HRESULT
CreateSwapChain(IDXGIFactory1 *pFactory, MTLD3D11Device *pDevice, HWND hWnd,
                const DXGI_SWAP_CHAIN_DESC1 *pDesc,
                const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *pFullscreenDesc,
                IDXGISwapChain1 **ppSwapChain);

} // namespace dxmt