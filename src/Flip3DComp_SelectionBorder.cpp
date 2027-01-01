#include "Flip3DComp.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {
constexpr int kPad = 18;
struct RGB { unsigned char r,g,b; };
RGB AccentLight() {
    // Use DWM's actual colorization color rather than AccentPalette[0],
    // which is not guaranteed to represent the selected accent color.
    DWORD color = 0; BOOL opaque = FALSE;
    if (SUCCEEDED(DwmGetColorizationColor(&color, &opaque))) {
        auto lighten = [](BYTE c) -> BYTE {
            return (BYTE)std::clamp((float)c + (255.f - c) * 0.42f, 0.f, 255.f);
        };
        return { lighten((BYTE)(color >> 16)), lighten((BYTE)(color >> 8)), lighten((BYTE)color) };
    }
    return { 72, 190, 255 };
}
float roundedDistance(float x, float y, float cx, float cy, float halfW, float halfH, float radius) {
    const float qx = std::fabs(x-cx) - halfW + radius;
    const float qy = std::fabs(y-cy) - halfH + radius;
    return std::sqrt(std::max(qx,0.f)*std::max(qx,0.f) + std::max(qy,0.f)*std::max(qy,0.f))
         + std::min(std::max(qx,qy),0.f) - radius;
}
float coverage(float d) { return std::clamp(0.5f - d, 0.f, 1.f); }
}

HRESULT Flip3DComp::CreateSelectionBorder(CardModel& card) {
    if (!m_d3dDevice || !m_dcompDevice || !card.m_containerVisual) return E_FAIL;
    const int w = card.m_srcWidth, h = card.m_srcHeight;
    if (w < 1 || h < 1 || w > 8192 || h > 8192) return E_INVALIDARG;
    const int tw = w + 2*kPad, th = h + 2*kPad;
    std::vector<uint32_t> pixels((size_t)tw * th, 0);
    const RGB accent = AccentLight();
    const float cx = tw * 0.5f, cy = th * 0.5f;
    // Slightly separated from the window: dark inside, dark-blue body, bright outer rim.
    const float outerHalfW = w*0.5f + 9.5f, outerHalfH = h*0.5f + 9.5f;
    // Match the existing card clip curvature after expanding the outline.
    // An outward offset of a rounded rectangle increases its corner radius
    // by the same amount. Keep the radius in sync with the card clip.
    const float borderOutset = outerHalfW - w * 0.5f;
    const float outerRadius = kCardCornerRadiusPx + borderOutset;
    for (int y=0; y<th; ++y) for (int x=0; x<tw; ++x) {
        const float px = x+0.5f, py = y+0.5f;
        const float d = roundedDistance(px,py,cx,cy,outerHalfW,outerHalfH,outerRadius);
        const float outer = coverage(d);
        const float rimInside = coverage(d + 2.5f);
        const float innerInside = coverage(d + 5.2f);
        const float hole = coverage(d + 6.5f);
        const float bright = std::max(0.f, outer-rimInside);
        const float body = std::max(0.f, rimInside-innerInside);
        const float dark = std::max(0.f, innerInside-hole);
        float alpha = std::clamp(bright+body+dark,0.f,1.f);
        if (alpha <= 0.f) continue;
        const float r = (accent.r*bright + accent.r*0.38f*body + 12.f*dark);
        const float g = (accent.g*bright + accent.g*0.38f*body + 16.f*dark);
        const float b = (accent.b*bright + accent.b*0.48f*body + 28.f*dark);
        const auto chan = [](float v)->uint32_t { return (uint32_t)std::clamp(v,0.f,255.f); };
        pixels[(size_t)y*tw+x] = (chan(alpha*255.f)<<24) | (chan(r)<<16) | (chan(g)<<8) | chan(b);
    }
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width=tw; desc.Height=th; desc.MipLevels=1; desc.ArraySize=1;
    desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count=1;
    desc.Usage=D3D11_USAGE_DEFAULT; desc.BindFlags=D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA data = {}; data.pSysMem=pixels.data(); data.SysMemPitch=tw*4;
    HRESULT hr = m_d3dDevice->CreateTexture2D(&desc,&data,&card.m_selectionBorderTexture);
    if (FAILED(hr)) return hr;
    // A raw IDXGISurface is NOT valid SetContent input. Use a DComp surface.
    ComPtr<IDCompositionSurface> compositionSurface;
    hr = m_dcompDevice->CreateSurface(tw, th, DXGI_FORMAT_B8G8R8A8_UNORM,
                                      DXGI_ALPHA_MODE_PREMULTIPLIED, &compositionSurface);
    if (FAILED(hr)) return hr;
    ComPtr<IDXGISurface> drawSurface;
    POINT drawOffset = {};
    hr = compositionSurface->BeginDraw(nullptr, IID_PPV_ARGS(&drawSurface), &drawOffset);
    if (FAILED(hr)) return hr;
    ComPtr<ID3D11Texture2D> destination;
    hr = drawSurface.As(&destination);
    if (SUCCEEDED(hr)) {
        ComPtr<ID3D11DeviceContext> context;
        m_d3dDevice->GetImmediateContext(&context);
        if (!context) hr = E_FAIL;
        else {
            D3D11_BOX src = { 0, 0, 0, (UINT)tw, (UINT)th, 1 };
            context->CopySubresourceRegion(destination.Get(), 0,
                (UINT)drawOffset.x, (UINT)drawOffset.y, 0,
                card.m_selectionBorderTexture.Get(), 0, &src);
        }
    }
    drawSurface.Reset();
    HRESULT endHr = compositionSurface->EndDraw();
    if (FAILED(hr)) return hr;
    if (FAILED(endHr)) return endHr;
    ComPtr<IDCompositionVisual2> visual;
    hr = m_dcompDevice->CreateVisual(&visual);
    if (FAILED(hr)) return hr;
    hr = visual->SetContent(compositionSurface.Get());
    if (FAILED(hr)) return hr;
    visual->SetOffsetX((float)-kPad);
    visual->SetOffsetY((float)-kPad);
    hr = visual.As(&card.m_selectionBorderVisual);
    if (FAILED(hr)) return hr;
    card.m_selectionBorderVisual->SetVisible(FALSE);
    return card.m_containerVisual->AddVisual(card.m_selectionBorderVisual.Get(), TRUE, nullptr);
}

void Flip3DComp::UpdateSelectionBorder() {
    // Rebuild the cached color textures when the DWM accent color changes.
    // This also works when settings change while Flip3D remains open.
    static bool haveLastColor = false;
    static DWORD lastColor = 0;
    DWORD currentColor = 0;
    BOOL opaque = FALSE;
    if (SUCCEEDED(DwmGetColorizationColor(&currentColor, &opaque))) {
        if (haveLastColor && currentColor != lastColor) {
            for (auto& card : m_cards) {
                if (!card.m_containerVisual) continue;
                if (card.m_selectionBorderVisual) {
                    card.m_containerVisual->RemoveVisual(card.m_selectionBorderVisual.Get());
                    card.m_selectionBorderVisual.Reset();
                    card.m_selectionBorderTexture.Reset();
                }
                CreateSelectionBorder(card);
            }
        }
        haveLastColor = true;
        lastColor = currentColor;
    }

    HWND keyboardHwnd = nullptr;
    HWND hoverHwnd = nullptr;
    if (m_state == ViewState::Interactive) {
        float nearest = 1e10f;
        for (int i = 0; i < (int)m_cards.size(); ++i) {
            const float slot = GetCardDisplaySlot(i);
            if (slot < -0.5f || slot >= (float)kMaxVisibleCards) continue;
            const float dist = std::fabs(slot);
            if (dist < nearest) {
                nearest = dist;
                keyboardHwnd = m_cards[(size_t)i].m_hwnd;
            }
        }
        // Hover is updated only by WM_MOUSEMOVE. TAB does not re-enable hover
        // merely because the pointer is stationary over another moving card.
        hoverHwnd = (FindCardIndex(m_hitHwnd) >= 0) ? m_hitHwnd : nullptr;
    }
    // Exactly ONE border. Last input type wins, with sensible fallback.
    HWND active = m_borderKeyboardMode ? keyboardHwnd : hoverHwnd;
    for (auto& card : m_cards)
        if (card.m_selectionBorderVisual)
            card.m_selectionBorderVisual->SetVisible(active && card.m_hwnd == active ? TRUE : FALSE);
}
