/*
 * audio_wasapi_notify.c - IMMNotificationClient for device changes (E5b).
 *
 * Any render-endpoint invalidation (default change, removal, non-active
 * state) calls the sink's on_lost callback, which sets an atomic flag. The
 * render thread turns that into WN_AUDIO_SINK_DEVICE_LOST and the session
 * emits AUDIO_DEVICE_LOST/RESTORED on the UI thread.
 */
#include <stdlib.h>
#include <string.h>

#include "audio_wasapi_internal.h"

static const GUID wn_iid_unknown = {
    0x00000000, 0x0000, 0x0000,
    { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 }
};
static const GUID wn_iid_notification_client = {
    0x7991EEC9, 0x7E89, 0x4D85,
    { 0x83, 0x90, 0x6C, 0x70, 0x3C, 0xEC, 0x60, 0xC0 }
};

struct WnWasapiNotify {
    const IMMNotificationClientVtbl *lpVtbl;
    LONG refs;
    int registered;
    void (*on_lost)(void *context);
    void *context;
};

static WnWasapiNotify *notify_from(IMMNotificationClient *self)
{
    return (WnWasapiNotify *)self;
}

static HRESULT STDMETHODCALLTYPE notify_query(IMMNotificationClient *self,
                                              REFIID riid, void **object)
{
    WnWasapiNotify *notify = notify_from(self);
    if (object == NULL) {
        return E_POINTER;
    }
    if (IsEqualGUID(riid, &wn_iid_unknown) ||
        IsEqualGUID(riid, &wn_iid_notification_client)) {
        *object = notify;
        InterlockedIncrement(&notify->refs);
        return S_OK;
    }
    *object = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE notify_addref(IMMNotificationClient *self)
{
    return (ULONG)InterlockedIncrement(&notify_from(self)->refs);
}

static ULONG STDMETHODCALLTYPE notify_release(IMMNotificationClient *self)
{
    LONG refs = InterlockedDecrement(&notify_from(self)->refs);
    return (ULONG)(refs > 0 ? refs : 0);
}

static HRESULT STDMETHODCALLTYPE notify_state_changed(
    IMMNotificationClient *self, LPCWSTR device_id, DWORD new_state)
{
    WnWasapiNotify *notify = notify_from(self);
    (void)device_id;
    if (new_state != DEVICE_STATE_ACTIVE && notify->on_lost != NULL) {
        notify->on_lost(notify->context);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE notify_added(IMMNotificationClient *self,
                                              LPCWSTR device_id)
{
    (void)self;
    (void)device_id;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE notify_removed(IMMNotificationClient *self,
                                                LPCWSTR device_id)
{
    WnWasapiNotify *notify = notify_from(self);
    (void)device_id;
    if (notify->on_lost != NULL) {
        notify->on_lost(notify->context);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE notify_default_changed(
    IMMNotificationClient *self, EDataFlow flow, ERole role, LPCWSTR device_id)
{
    WnWasapiNotify *notify = notify_from(self);
    (void)role;
    (void)device_id;
    if (flow == eRender && notify->on_lost != NULL) {
        notify->on_lost(notify->context);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE notify_property_changed(
    IMMNotificationClient *self, LPCWSTR device_id, const PROPERTYKEY key)
{
    (void)self;
    (void)device_id;
    (void)key;
    return S_OK;
}

static const IMMNotificationClientVtbl g_notify_vtbl = {
    notify_query,
    notify_addref,
    notify_release,
    notify_state_changed,
    notify_added,
    notify_removed,
    notify_default_changed,
    notify_property_changed
};

WnWasapiNotify *wn_wasapi_notify_create(void (*on_lost)(void *context),
                                        void *context)
{
    WnWasapiNotify *notify = (WnWasapiNotify *)calloc(1, sizeof(*notify));
    if (notify == NULL) {
        return NULL;
    }
    notify->lpVtbl = &g_notify_vtbl;
    notify->refs = 1;
    notify->on_lost = on_lost;
    notify->context = context;
    return notify;
}

int wn_wasapi_notify_register(WnWasapiNotify *notify,
                              IMMDeviceEnumerator *enumerator)
{
    HRESULT hr;
    if (notify == NULL || enumerator == NULL) {
        return -1;
    }
    hr = enumerator->lpVtbl->RegisterEndpointNotificationCallback(
        enumerator, (IMMNotificationClient *)notify);
    if (FAILED(hr)) {
        return -1;
    }
    notify->registered = 1;
    return 0;
}

void wn_wasapi_notify_unregister(WnWasapiNotify *notify,
                                 IMMDeviceEnumerator *enumerator)
{
    if (notify == NULL || enumerator == NULL || !notify->registered) {
        return;
    }
    (void)enumerator->lpVtbl->UnregisterEndpointNotificationCallback(
        enumerator, (IMMNotificationClient *)notify);
    notify->registered = 0;
}

void wn_wasapi_notify_destroy(WnWasapiNotify *notify,
                              IMMDeviceEnumerator *enumerator)
{
    if (notify == NULL) {
        return;
    }
    wn_wasapi_notify_unregister(notify, enumerator);
    notify->on_lost = NULL;
    notify->context = NULL;
    free(notify);
}
