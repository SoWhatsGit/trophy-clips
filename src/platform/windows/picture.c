/* SPDX-License-Identifier: GPL-3.0-or-later */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3dcompiler.h>

#include "core/os.h"
#include "platform/windows/picture.h"

#include <stdlib.h>
#include <string.h>

#define RELEASE(p) \
    do \
    { \
        if (p) \
            IUnknown_Release((IUnknown *)(p)); \
        (p) = NULL; \
    } while (0)

/* Must match cbuffer c. */
typedef struct
{
    int32_t w, h, x, y, rotation, blend;
    float white, peak;
} constants;

static const char source[] =
    "cbuffer c : register(b0) { int2 size; int2 at; int rotation; int blend; float white; float peak; };\n"
    "Texture2D<float4> tex : register(t0);\n"
    "Texture2D<float4> under : register(t1);\n"
    "SamplerState smooth : register(s0);\n"
    "float4 everything(uint i : SV_VertexID) : SV_Position {\n" /* one triangle that covers it; clockwise, or it is left out */
    "  return float4(i == 2 ? 3.0 : -1.0, i == 1 ? 3.0 : -1.0, 0.0, 1.0);\n"
    "}\n"
    "int2 turned(int2 p) {\n" /* monitors on their side: it comes as the panel scans it out */
    "  if (rotation == 2) return int2(p.y, size.x - 1 - p.x);\n"
    "  if (rotation == 3) return size - 1 - p;\n"
    "  if (rotation == 4) return int2(size.y - 1 - p.y, p.x);\n"
    "  return p;\n"
    "}\n"
    "float4 turn(float4 pos : SV_Position) : SV_Target {\n"
    "  return float4(tex.Load(int3(turned(int2(pos.xy)), 0)).rgb, 1.0);\n"
    "}\n"
    /* scRGB, where 1 is 80 cd/m2, to normal colours; the same curve as on Linux (nv12.c) */
    "float4 hdr(float4 pos : SV_Position) : SV_Target {\n"
    "  float3 l = max(tex.Load(int3(turned(int2(pos.xy)), 0)).rgb * 80.0 / white, 0.0);\n"
    "  float m = max(max(l.r, l.g), l.b);\n"
    "  if (m > 0.75) {\n"
    "    float t = (m - 0.75) / 0.25, p = max((peak / white - 0.75) / 0.25, 1.0);\n"
    "    l *= min(0.75 + 0.25 * t * (1.0 + t / (p * p)) / (1.0 + t), 1.0) / m;\n"
    "  }\n"
    "  float3 low = l * 12.92, high = 1.055 * pow(max(l, 0.0001), 1.0 / 2.4) - 0.055;\n"
    "  return float4(l <= 0.0031308 ? low : high, 1.0);\n"
    "}\n"
    "float4 cursor(float4 pos : SV_Position) : SV_Target {\n"
    "  int3 p = int3(int2(pos.xy) - at, 0);\n"
    "  float4 s = tex.Load(p);\n"
    "  float3 d = under.Load(p).rgb;\n"
    "  if (blend) return float4(lerp(d, s.rgb, s.a), 1.0);\n"
    "  uint3 a = uint3(round(d * 255.0)), b = uint3(round(s.rgb * 255.0));\n"
    "  return float4((s.a > 0.5 ? a ^ b : b) / 255.0, 1.0);\n"
    "}\n"
    /* Four bytes in a row to a pixel, as in nv12.c. */
    "float luma(int x, int y) {\n"
    "  float3 c = tex.Load(int3(min(x, size.x - 1), y, 0)).rgb;\n"
    "  return (16.0 + 219.0 * dot(c, float3(0.2126, 0.7152, 0.0722))) / 255.0;\n"
    "}\n"
    "float2 chroma(int x, int y) {\n"
    "  float2 p = float2(x, y + 1);\n"
    "  float3 c = 0.5 * (tex.SampleLevel(smooth, p / float2(size), 0).rgb +\n"
    "                    tex.SampleLevel(smooth, (p + float2(1.0, 0.0)) / float2(size), 0).rgb);\n"
    "  float l = dot(c, float3(0.2126, 0.7152, 0.0722));\n"
    "  return (128.0 + 224.0 * float2((c.b - l) / 1.8556, (c.r - l) / 1.5748)) / 255.0;\n"
    "}\n"
    "float4 nv12(float4 pos : SV_Position) : SV_Target {\n"
    "  int x = int(pos.x) * 4, y = int(pos.y);\n"
    "  if (y < size.y) return float4(luma(x, y), luma(x + 1, y), luma(x + 2, y), luma(x + 3, y));\n"
    "  y = (y - size.y) * 2;\n"
    "  return float4(chroma(x, y), chroma(x + 2, y));\n"
    "}\n"
    /* The same for textures that are NV12 themselves. */
    "float4 card_luma(float4 pos : SV_Position) : SV_Target {\n"
    "  return luma(int(pos.x), int(pos.y));\n"
    "}\n"
    "float4 card_chroma(float4 pos : SV_Position) : SV_Target {\n"
    "  return float4(chroma(int(pos.x) * 2, int(pos.y) * 2), 0.0, 1.0);\n"
    "}\n";

enum
{
    EVERYTHING, /* the vertex shader */
    TURN,
    HDR,
    CURSOR,
    NV12,
    CARD_LUMA,
    CARD_CHROMA,
    N_SHADERS
};

typedef struct
{
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *in;
    ID3D11RenderTargetView *out;
} surface;

struct cb_picture
{
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps[N_SHADERS];
    ID3D11SamplerState *smooth;
    ID3D11Buffer *buffer;
    constants c;
    surface picture, nv12, shape, under;
    ID3D11Texture2D *read; /* nv12, where the processor can read it */
    int shape_w, shape_h;
};

static HRESULT compile(int i, ID3DBlob **code)
{
    static const char *const names[N_SHADERS] = { "everything", "turn", "hdr", "cursor", "nv12", "card_luma", "card_chroma" };
    /* Kept, as the screen may change its mode often. Only one thread comes here. */
    static ID3DBlob *known[N_SHADERS];
    ID3DBlob *err = NULL;
    HRESULT r = S_OK;
    if (!known[i])
        r = D3DCompile(source, sizeof source - 1, NULL, NULL, NULL, names[i],
                       i == EVERYTHING ? "vs_4_0" : "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                       &known[i], &err);
    if (FAILED(r))
        LOGE("shader %s: %s", names[i], err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?");
    RELEASE(err);
    *code = known[i];
    return r;
}

static HRESULT surface_new(cb_picture *p, surface *s, int w, int h, DXGI_FORMAT format, bool drawn,
                           const D3D11_SUBRESOURCE_DATA *data)
{
    D3D11_TEXTURE2D_DESC d = { .Width = (UINT)w, .Height = (UINT)h, .MipLevels = 1, .ArraySize = 1, .Format = format, .SampleDesc = { 1, 0 }, .BindFlags = D3D11_BIND_SHADER_RESOURCE | (drawn ? D3D11_BIND_RENDER_TARGET : 0) };
    HRESULT r = ID3D11Device_CreateTexture2D(p->dev, &d, data, &s->tex);
    if (SUCCEEDED(r))
        r = ID3D11Device_CreateShaderResourceView(p->dev, (ID3D11Resource *)s->tex, NULL, &s->in);
    if (SUCCEEDED(r) && drawn)
        r = ID3D11Device_CreateRenderTargetView(p->dev, (ID3D11Resource *)s->tex, NULL, &s->out);
    return r;
}

static void surface_free(surface *s)
{
    RELEASE(s->out);
    RELEASE(s->in);
    RELEASE(s->tex);
}

void cb_picture_free(cb_picture **pp)
{
    cb_picture *p = *pp;
    if (!p)
        return;
    surface_free(&p->picture);
    surface_free(&p->nv12);
    surface_free(&p->shape);
    surface_free(&p->under);
    RELEASE(p->read);
    RELEASE(p->buffer);
    RELEASE(p->smooth);
    for (int i = 0; i < N_SHADERS; i++)
        RELEASE(p->ps[i]);
    RELEASE(p->vs);
    RELEASE(p->ctx);
    RELEASE(p->dev);
    free(p);
    *pp = NULL;
}

HRESULT cb_picture_open(cb_picture **pp, ID3D11Device *dev, int w, int h, DXGI_MODE_ROTATION rotation,
                        float white, float peak)
{
    cb_picture *p = *pp = calloc(1, sizeof *p);
    if (!p)
        return E_OUTOFMEMORY;
    p->dev = dev;
    ID3D11Device_AddRef(dev);
    ID3D11Device_GetImmediateContext(dev, &p->ctx);
    bool side = rotation == DXGI_MODE_ROTATION_ROTATE90 || rotation == DXGI_MODE_ROTATION_ROTATE270;
    p->c = (constants){ .w = side ? h : w, .h = side ? w : h, .rotation = (int)rotation, .white = white, .peak = peak };

    HRESULT r = S_OK;
    for (int i = 0; i < N_SHADERS && SUCCEEDED(r); i++)
    {
        ID3DBlob *b;
        if (FAILED(r = compile(i, &b)))
            break;
        const void *code = ID3D10Blob_GetBufferPointer(b);
        SIZE_T size = ID3D10Blob_GetBufferSize(b);
        r = i == EVERYTHING ? ID3D11Device_CreateVertexShader(dev, code, size, NULL, &p->vs)
                            : ID3D11Device_CreatePixelShader(dev, code, size, NULL, &p->ps[i]);
    }
    D3D11_SAMPLER_DESC sd = { .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP, .ComparisonFunc = D3D11_COMPARISON_NEVER, .MaxLOD = D3D11_FLOAT32_MAX };
    if (SUCCEEDED(r))
        r = ID3D11Device_CreateSamplerState(dev, &sd, &p->smooth);
    D3D11_BUFFER_DESC bd = { .ByteWidth = sizeof(constants), .BindFlags = D3D11_BIND_CONSTANT_BUFFER };
    if (SUCCEEDED(r))
        r = ID3D11Device_CreateBuffer(dev, &bd, NULL, &p->buffer);
    if (SUCCEEDED(r))
        r = surface_new(p, &p->picture, p->c.w, p->c.h, DXGI_FORMAT_B8G8R8A8_UNORM, true, NULL);
    if (SUCCEEDED(r))
        r = surface_new(p, &p->nv12, (p->c.w + 3) / 4, p->c.h + (p->c.h + 1) / 2, DXGI_FORMAT_R8G8B8A8_UNORM, true, NULL);
    if (SUCCEEDED(r))
    {
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc(p->nv12.tex, &d);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        r = ID3D11Device_CreateTexture2D(dev, &d, NULL, &p->read);
    }
    if (FAILED(r))
        cb_picture_free(pp);
    return r;
}

static void draw(cb_picture *p, int shader, ID3D11RenderTargetView *to, ID3D11ShaderResourceView *a,
                 ID3D11ShaderResourceView *b, D3D11_RECT area)
{
    ID3D11ShaderResourceView *in[2] = { a, b };
    D3D11_VIEWPORT vp = { (float)area.left, (float)area.top, (float)(area.right - area.left), (float)(area.bottom - area.top), 0, 1 };
    ID3D11DeviceContext_UpdateSubresource(p->ctx, (ID3D11Resource *)p->buffer, 0, NULL, &p->c, 0, 0);
    /* First what is drawn on: a texture still drawn on cannot be read from. */
    ID3D11DeviceContext_OMSetRenderTargets(p->ctx, 1, &to, NULL);
    ID3D11DeviceContext_RSSetViewports(p->ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(p->ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(p->ctx, p->vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(p->ctx, p->ps[shader], NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(p->ctx, 0, 1, &p->buffer);
    ID3D11DeviceContext_PSSetSamplers(p->ctx, 0, 1, &p->smooth);
    ID3D11DeviceContext_PSSetShaderResources(p->ctx, 0, 2, in);
    ID3D11DeviceContext_Draw(p->ctx, 3, 0);
    in[0] = in[1] = NULL;
    ID3D11DeviceContext_PSSetShaderResources(p->ctx, 0, 2, in);
}

HRESULT cb_picture_take(cb_picture *p, ID3D11Texture2D *tex)
{
    if (p->c.white <= 0 && p->c.rotation <= DXGI_MODE_ROTATION_IDENTITY)
    {
        ID3D11DeviceContext_CopyResource(p->ctx, (ID3D11Resource *)p->picture.tex, (ID3D11Resource *)tex);
        return S_OK;
    }
    ID3D11ShaderResourceView *in = NULL;
    HRESULT r = ID3D11Device_CreateShaderResourceView(p->dev, (ID3D11Resource *)tex, NULL, &in);
    if (SUCCEEDED(r))
        draw(p, p->c.white > 0 ? HDR : TURN, p->picture.out, in, NULL, (D3D11_RECT){ 0, 0, p->c.w, p->c.h });
    RELEASE(in);
    return r;
}

HRESULT cb_picture_shape(cb_picture *p, const DXGI_OUTDUPL_POINTER_SHAPE_INFO *s, const uint8_t *data)
{
    bool mono = s->Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
    int w = (int)s->Width, h = (int)s->Height / (mono ? 2 : 1);
    surface_free(&p->shape);
    surface_free(&p->under);
    p->shape_w = p->shape_h = 0;
    if (w < 1 || h < 1)
        return S_OK;
    D3D11_SUBRESOURCE_DATA d = { .pSysMem = data, .SysMemPitch = s->Pitch };
    uint8_t *px = NULL;
    if (mono)
    {
        /* An AND mask, and below it an XOR mask; made into the other kind that inverts:
         * where alpha is set the colour is XORed, elsewhere it replaces. */
        if (!(px = malloc((size_t)w * h * 4)))
            return E_OUTOFMEMORY;
        for (int y = 0; y < h; y++)
        {
            for (int x = 0; x < w; x++)
            {
                const uint8_t *keep = data + (size_t)y * s->Pitch + (x >> 3);
                const uint8_t *flip = keep + (size_t)h * s->Pitch;
                int bit = 0x80 >> (x & 7);
                uint8_t *o = px + ((size_t)y * w + x) * 4;
                o[0] = o[1] = o[2] = *flip & bit ? 255 : 0;
                o[3] = *keep & bit ? 255 : 0;
            }
        }
        d = (D3D11_SUBRESOURCE_DATA){ .pSysMem = px, .SysMemPitch = (UINT)w * 4 };
    }
    HRESULT r = surface_new(p, &p->shape, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, false, &d);
    if (SUCCEEDED(r))
        r = surface_new(p, &p->under, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, false, NULL);
    free(px);
    if (FAILED(r))
        return r;
    p->shape_w = w;
    p->shape_h = h;
    p->c.blend = s->Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR;
    return S_OK;
}

/* luma and chroma, or neither: then both go to p->nv12. */
static void draw_nv12(cb_picture *p, bool cursor, int x, int y, ID3D11RenderTargetView *luma,
                      ID3D11RenderTargetView *chroma)
{
    ID3D11Resource *picture = (ID3D11Resource *)p->picture.tex, *under = (ID3D11Resource *)p->under.tex;
    /* the part of the cursor that lies on the screen */
    D3D11_RECT a = { x > 0 ? x : 0, y > 0 ? y : 0, x + p->shape_w < p->c.w ? x + p->shape_w : p->c.w, y + p->shape_h < p->c.h ? y + p->shape_h : p->c.h };
    cursor = cursor && p->shape_w && a.left < a.right && a.top < a.bottom;
    if (cursor)
    {
        D3D11_BOX box = { (UINT)a.left, (UINT)a.top, 0, (UINT)a.right, (UINT)a.bottom, 1 };
        ID3D11DeviceContext_CopySubresourceRegion(p->ctx, under, 0, (UINT)(a.left - x), (UINT)(a.top - y), 0, picture, 0, &box);
        p->c.x = x;
        p->c.y = y;
        draw(p, CURSOR, p->picture.out, p->shape.in, p->under.in, a);
    }
    if (luma)
    {
        draw(p, CARD_LUMA, luma, p->picture.in, NULL, (D3D11_RECT){ 0, 0, p->c.w, p->c.h });
        draw(p, CARD_CHROMA, chroma, p->picture.in, NULL, (D3D11_RECT){ 0, 0, p->c.w / 2, p->c.h / 2 });
    }
    else
    {
        draw(p, NV12, p->nv12.out, p->picture.in, NULL, (D3D11_RECT){ 0, 0, (p->c.w + 3) / 4, p->c.h + (p->c.h + 1) / 2 });
    }
    if (cursor) /* the picture may be needed again */
    {
        D3D11_BOX box = { (UINT)(a.left - x), (UINT)(a.top - y), 0, (UINT)(a.right - x), (UINT)(a.bottom - y), 1 };
        ID3D11DeviceContext_CopySubresourceRegion(p->ctx, picture, 0, (UINT)a.left, (UINT)a.top, 0, under, 0, &box);
    }
}

void cb_picture_draw(cb_picture *p, bool cursor, int x, int y, ID3D11RenderTargetView *luma,
                     ID3D11RenderTargetView *chroma)
{
    draw_nv12(p, cursor, x, y, luma, chroma);
    ID3D11DeviceContext_OMSetRenderTargets(p->ctx, 0, NULL, NULL); /* others are to read it */
    ID3D11DeviceContext_Flush(p->ctx);                             /* nobody waits for it here, so it would lie around */
}

void cb_picture_size(const cb_picture *p, int *w, int *h)
{
    *w = p->c.w;
    *h = p->c.h;
}

HRESULT cb_picture_fetch(cb_picture *p, bool cursor, int x, int y, uint8_t **px, int *stride, int *w,
                         int *h)
{
    draw_nv12(p, cursor, x, y, NULL, NULL);
    ID3D11DeviceContext_CopyResource(p->ctx, (ID3D11Resource *)p->read, (ID3D11Resource *)p->nv12.tex);
    D3D11_MAPPED_SUBRESOURCE m;
    HRESULT r = ID3D11DeviceContext_Map(p->ctx, (ID3D11Resource *)p->read, 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(r))
        return r;
    *px = m.pData;
    *stride = (int)m.RowPitch;
    *w = p->c.w;
    *h = p->c.h;
    return S_OK;
}

void cb_picture_done(cb_picture *p)
{
    ID3D11DeviceContext_Unmap(p->ctx, (ID3D11Resource *)p->read, 0);
}
