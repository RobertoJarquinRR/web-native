/*
 * readback.c - BGRA capture and PNG encoding via WIC.
 *
 * Private to renderer/d3d11: no D3D11 type or helper crosses wn_renderer.h.
 */
#include "internal.h"

/* ------------------------------------------------------------- screenshot */

static int write_png_bgra(WnD3D11 *gpu, const char *path, const unsigned char *pixels,
                          int width, int height, UINT stride)
{
    wchar_t wide[1024];
    IWICStream *stream = NULL;
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    IWICBitmap *bitmap = NULL;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    HRESULT hr;
    int result = 1;

    if (gpu->wic == NULL) {
        hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                              &IID_IWICImagingFactory, (void **)&gpu->wic);
        if (FAILED(hr) || gpu->wic == NULL) {
            return 1;
        }
    }
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wide,
                            (int)(sizeof(wide) / sizeof(wide[0]))) <= 0) {
        return 1;
    }
    hr = gpu->wic->lpVtbl->CreateStream(gpu->wic, &stream);
    if (FAILED(hr)) goto fail;
    hr = stream->lpVtbl->InitializeFromFilename(stream, wide, GENERIC_WRITE);
    if (FAILED(hr)) goto fail;
    hr = gpu->wic->lpVtbl->CreateEncoder(gpu->wic, &GUID_ContainerFormatPng, NULL,
                                        &encoder);
    if (FAILED(hr)) goto fail;
    hr = encoder->lpVtbl->Initialize(encoder, (IStream *)stream, WICBitmapEncoderNoCache);
    if (FAILED(hr)) goto fail;
    hr = encoder->lpVtbl->CreateNewFrame(encoder, &frame, NULL);
    if (FAILED(hr)) goto fail;
    hr = frame->lpVtbl->Initialize(frame, NULL);
    if (FAILED(hr)) goto fail;
    hr = frame->lpVtbl->SetSize(frame, (UINT)width, (UINT)height);
    if (FAILED(hr)) goto fail;
    hr = frame->lpVtbl->SetPixelFormat(frame, &format);
    if (FAILED(hr)) goto fail;
    hr = gpu->wic->lpVtbl->CreateBitmapFromMemory(
        gpu->wic, (UINT)width, (UINT)height, &GUID_WICPixelFormat32bppBGRA, stride,
        stride * (UINT)height, (BYTE *)pixels, &bitmap);
    if (FAILED(hr)) goto fail;
    hr = frame->lpVtbl->WriteSource(frame, (IWICBitmapSource *)bitmap, NULL);
    if (FAILED(hr)) goto fail;
    hr = frame->lpVtbl->Commit(frame);
    if (FAILED(hr)) goto fail;
    hr = encoder->lpVtbl->Commit(encoder);
    if (FAILED(hr)) goto fail;
    result = 0;

fail:
    if (bitmap != NULL) bitmap->lpVtbl->Release(bitmap);
    if (frame != NULL) frame->lpVtbl->Release(frame);
    if (encoder != NULL) encoder->lpVtbl->Release(encoder);
    if (stream != NULL) stream->lpVtbl->Release(stream);
    return result;
}

int wn_d3d11_capture_backbuffer(WnD3D11 *gpu, const char *path)
{
    D3D11_TEXTURE2D_DESC desc;
    D3D11_MAPPED_SUBRESOURCE mapped;
    ID3D11Texture2D *staging = NULL;
    HRESULT hr;
    int result = 1;

    if (gpu->backbuffer == NULL || gpu->context == NULL) {
        return 1;
    }
    gpu->backbuffer->lpVtbl->GetDesc(gpu->backbuffer, &desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    hr = gpu->device->lpVtbl->CreateTexture2D(gpu->device, &desc, NULL, &staging);
    if (FAILED(hr) || staging == NULL) {
        return 1;
    }
    /* The backbuffer is still bound as the render target; unbind it before
     * reading it back so the debug layer stays clean. */
    gpu->context->lpVtbl->OMSetRenderTargets(gpu->context, 0, NULL, NULL);
    gpu->context->lpVtbl->CopyResource(gpu->context, (ID3D11Resource *)staging,
                                       (ID3D11Resource *)gpu->backbuffer);
    memset(&mapped, 0, sizeof(mapped));
    hr = gpu->context->lpVtbl->Map(gpu->context, (ID3D11Resource *)staging, 0,
                                   D3D11_MAP_READ, 0, &mapped);
    if (SUCCEEDED(hr)) {
        result = write_png_bgra(gpu, path, (const unsigned char *)mapped.pData,
                                (int)desc.Width, (int)desc.Height, mapped.RowPitch);
        gpu->context->lpVtbl->Unmap(gpu->context, (ID3D11Resource *)staging, 0);
    }
    staging->lpVtbl->Release(staging);
    return result;
}
