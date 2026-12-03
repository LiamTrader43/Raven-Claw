// H.264 encoding and decoding with Windows Media Foundation transforms.
//
// Encoder: the first hardware H.264 encoder MFT that accepts NV12 in system
// memory (NVIDIA, AMD and Intel drivers provide one), else Microsoft's
// software encoder. Hardware encoder MFTs are asynchronous: they announce
// when they want input and when output is ready through events. Settings for
// streaming: low-latency mode, constant bitrate, no B-frames, a keyframe
// every 2 s and on request (after packet loss).
// Decoder: Microsoft's H.264 decoder MFT in low-latency mode.

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <codecapi.h>
#include <wmcodecdsp.h>
#include <strmif.h>

extern "C" {
#include "mfcodec.h"
}

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "wmcodecdspuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "strmiids.lib")

template <class T> static void release(T *&p) {
    if (p) { p->Release(); p = nullptr; }
}

static bool mf_start(void) {
    static bool ok = [] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        return SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    }();
    return ok;
}

static void set_u32(ICodecAPI *api, const GUID &g, ULONG v) {
    if (!api) return;
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_UI4;
    var.ulVal = v;
    api->SetValue(&g, &var);
}

// ------------------------------------------------------------------ encoder

struct mf_encoder {
    IMFTransform *mft = nullptr;
    IMFMediaEventGenerator *events = nullptr;  // async (hardware) encoders only
    ICodecAPI *api = nullptr;
    int w = 0, h = 0, fps = 60;
    LONGLONG frame = 0;
    int need_input = 0;
    bool provides_samples = false;
    DWORD out_size = 0;
    char name[128] = "";
};

static bool configure(mf_encoder *e, int bitrate) {
    IMFAttributes *attrs = nullptr;
    UINT32 async = 0;
    if (SUCCEEDED(e->mft->GetAttributes(&attrs)) && attrs) {
        if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &async)) && async) attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        release(attrs);
    }
    if (async && FAILED(e->mft->QueryInterface(IID_PPV_ARGS(&e->events)))) return false;
    e->mft->QueryInterface(IID_PPV_ARGS(&e->api));
    set_u32(e->api, CODECAPI_AVLowLatencyMode, TRUE);
    set_u32(e->api, CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
    set_u32(e->api, CODECAPI_AVEncCommonMeanBitRate, (ULONG)bitrate);
    set_u32(e->api, CODECAPI_AVEncMPVDefaultBPictureCount, 0);
    set_u32(e->api, CODECAPI_AVEncMPVGOPSize, (ULONG)(e->fps * 2));
    set_u32(e->api, CODECAPI_AVEncCommonQualityVsSpeed, 30);

    IMFMediaType *out = nullptr, *in = nullptr;
    MFCreateMediaType(&out);
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    out->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)bitrate);
    MFSetAttributeSize(out, MF_MT_FRAME_SIZE, e->w, e->h);
    MFSetAttributeRatio(out, MF_MT_FRAME_RATE, e->fps, 1);
    MFSetAttributeRatio(out, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
    HRESULT hr = e->mft->SetOutputType(0, out, 0);
    release(out);
    if (FAILED(hr)) { LOGW("stream: encoder output type: %#lx", hr); return false; }

    for (DWORD i = 0;; i++) {
        if (FAILED(e->mft->GetInputAvailableType(0, i, &in))) break;
        GUID sub;
        if (SUCCEEDED(in->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12) break;
        release(in);
    }
    if (!in) MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(in, MF_MT_FRAME_SIZE, e->w, e->h);
    MFSetAttributeRatio(in, MF_MT_FRAME_RATE, e->fps, 1);
    MFSetAttributeRatio(in, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    hr = e->mft->SetInputType(0, in, 0);
    release(in);
    if (FAILED(hr)) { LOGW("stream: encoder input type: %#lx", hr); return false; }

    MFT_OUTPUT_STREAM_INFO info = {};
    e->mft->GetOutputStreamInfo(0, &info);
    e->provides_samples = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    e->out_size = info.cbSize ? info.cbSize : (DWORD)(e->w * e->h * 2);
    e->mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    e->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    e->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
}

extern "C" mf_encoder *mf_encoder_create(int w, int h, int fps, int bitrate) {
    if (!mf_start()) return nullptr;
    MFT_REGISTER_TYPE_INFO in = {MFMediaType_Video, MFVideoFormat_NV12}, out = {MFMediaType_Video, MFVideoFormat_H264};
    for (int pass = 0; pass < 2; pass++) {
        UINT32 flags = pass == 0 ? MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER
                                 : MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER;
        IMFActivate **acts = nullptr;
        UINT32 n = 0;
        if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, &in, &out, &acts, &n))) continue;
        mf_encoder *found = nullptr;
        for (UINT32 i = 0; i < n && !found; i++) {
            mf_encoder *e = new mf_encoder();
            e->w = w; e->h = h; e->fps = fps;
            WCHAR *fn = nullptr;
            UINT32 len = 0;
            if (SUCCEEDED(acts[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &fn, &len))) {
                WideCharToMultiByte(CP_UTF8, 0, fn, -1, e->name, sizeof e->name, nullptr, nullptr);
                CoTaskMemFree(fn);
            }
            if (SUCCEEDED(acts[i]->ActivateObject(IID_PPV_ARGS(&e->mft))) && configure(e, bitrate)) {
                found = e;
                LOGI("stream: video encoder %s (%s), %dx%d %d fps %d kbit/s", e->name, pass == 0 ? "hardware" : "software",
                     w, h, fps, bitrate / 1000);
            } else {
                LOGI("stream: encoder %s unusable", e->name);
                mf_encoder_destroy(e);
            }
        }
        for (UINT32 i = 0; i < n; i++) acts[i]->Release();
        CoTaskMemFree(acts);
        if (found) return found;
    }
    LOGW("stream: no usable H.264 encoder");
    return nullptr;
}

extern "C" void mf_encoder_destroy(mf_encoder *e) {
    if (!e) return;
    if (e->mft) {
        e->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        e->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        IMFShutdown *sd = nullptr;
        if (SUCCEEDED(e->mft->QueryInterface(IID_PPV_ARGS(&sd)))) { sd->Shutdown(); release(sd); }
    }
    release(e->api);
    release(e->events);
    release(e->mft);
    delete e;
}

extern "C" const char *mf_encoder_name(mf_encoder *e) { return e ? e->name : ""; }

static bool pull_output(mf_encoder *e, mf_packet_fn cb, void *ctx) {
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER ob = {};
        IMFSample *s = nullptr;
        IMFMediaBuffer *b = nullptr;
        if (!e->provides_samples) {
            MFCreateSample(&s);
            MFCreateMemoryBuffer(e->out_size, &b);
            s->AddBuffer(b);
            ob.pSample = s;
        }
        DWORD status = 0;
        HRESULT hr = e->mft->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) { release(b); release(s); return true; }
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            release(b); release(s);
            IMFMediaType *t = nullptr;
            if (SUCCEEDED(e->mft->GetOutputAvailableType(0, 0, &t))) { e->mft->SetOutputType(0, t, 0); release(t); }
            continue;
        }
        if (FAILED(hr)) { release(b); release(s); LOGW("stream: encoder output %#lx", hr); return false; }
        IMFSample *got = ob.pSample;
        IMFMediaBuffer *cb_buf = nullptr;
        if (got && SUCCEEDED(got->ConvertToContiguousBuffer(&cb_buf))) {
            BYTE *data;
            DWORD len;
            if (SUCCEEDED(cb_buf->Lock(&data, nullptr, &len))) {
                UINT32 key = 0;
                got->GetUINT32(MFSampleExtension_CleanPoint, &key);
                cb(ctx, data, len, key != 0);
                cb_buf->Unlock();
            }
            release(cb_buf);
        }
        if (e->provides_samples && got) got->Release();
        release(b); release(s);
        if (e->events) return true;  // async: one output per HaveOutput event
    }
}

extern "C" bool mf_encoder_encode(mf_encoder *e, const uint8_t *nv12, bool force_key, mf_packet_fn cb, void *ctx) {
    if (!e || !e->mft) return false;
    if (force_key) set_u32(e->api, CODECAPI_AVEncVideoForceKeyFrame, 1);
    DWORD size = (DWORD)(e->w * e->h * 3 / 2);
    IMFMediaBuffer *buf = nullptr;
    IMFSample *s = nullptr;
    if (FAILED(MFCreateMemoryBuffer(size, &buf))) return false;
    BYTE *dst;
    buf->Lock(&dst, nullptr, nullptr);
    memcpy(dst, nv12, size);
    buf->Unlock();
    buf->SetCurrentLength(size);
    MFCreateSample(&s);
    s->AddBuffer(buf);
    LONGLONG dur = 10000000LL / e->fps;
    s->SetSampleTime(e->frame * dur);
    s->SetSampleDuration(dur);
    e->frame++;
    bool ok = true;
    if (!e->events) {
        HRESULT hr = e->mft->ProcessInput(0, s, 0);
        if (FAILED(hr)) { LOGW("stream: encoder input %#lx", hr); ok = false; }
        else ok = pull_output(e, cb, ctx);
    } else {
        // Async: wait (up to 100 ms) until the encoder asks for input, sending
        // any output that arrives meanwhile; then wait briefly for this
        // frame's output so it goes out without an extra frame of delay.
        bool fed = false;
        DWORD start = GetTickCount();
        while (ok && (int)(GetTickCount() - start) < 100) {
            IMFMediaEvent *ev = nullptr;
            HRESULT hr = e->events->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
            if (hr == MF_E_NO_EVENTS_AVAILABLE) {
                if (fed && e->need_input == 0) { Sleep(1); continue; }
                if (!fed && e->need_input > 0) {
                    if (FAILED(e->mft->ProcessInput(0, s, 0))) { ok = false; break; }
                    e->need_input--;
                    fed = true;
                    continue;
                }
                Sleep(1);
                continue;
            }
            if (FAILED(hr)) { ok = false; break; }
            MediaEventType type;
            ev->GetType(&type);
            release(ev);
            if (type == METransformNeedInput) e->need_input++;
            else if (type == METransformHaveOutput) {
                ok = pull_output(e, cb, ctx);
                if (fed) break;
            }
        }
    }
    release(s);
    release(buf);
    return ok;
}

// ------------------------------------------------------------------ decoder

struct mf_decoder {
    IMFTransform *mft = nullptr;
    bool have_type = false;
    int w = 0, h = 0, pitch = 0;
    DWORD out_size = 0;
};

static bool decoder_output_type(mf_decoder *d) {
    for (DWORD i = 0;; i++) {
        IMFMediaType *t = nullptr;
        if (FAILED(d->mft->GetOutputAvailableType(0, i, &t))) return false;
        GUID sub;
        if (SUCCEEDED(t->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12) {
            HRESULT hr = d->mft->SetOutputType(0, t, 0);
            UINT32 w = 0, h = 0;
            MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
            UINT32 stride = 0;
            if (FAILED(t->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride))) stride = w;
            release(t);
            if (FAILED(hr)) return false;
            d->w = (int)w; d->h = (int)h; d->pitch = (int)stride;
            MFT_OUTPUT_STREAM_INFO info = {};
            d->mft->GetOutputStreamInfo(0, &info);
            d->out_size = info.cbSize ? info.cbSize : (DWORD)(stride * h * 3 / 2);
            d->have_type = true;
            LOGI("stream: decoding %ux%u", w, h);
            return true;
        }
        release(t);
    }
}

extern "C" mf_decoder *mf_decoder_create(void) {
    if (!mf_start()) return nullptr;
    mf_decoder *d = new mf_decoder();
    if (FAILED(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d->mft)))) {
        LOGW("stream: no H.264 decoder");
        delete d;
        return nullptr;
    }
    ICodecAPI *api = nullptr;
    if (SUCCEEDED(d->mft->QueryInterface(IID_PPV_ARGS(&api)))) {
        set_u32(api, CODECAPI_AVLowLatencyMode, TRUE);
        release(api);
    }
    IMFMediaType *in = nullptr;
    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    HRESULT hr = d->mft->SetInputType(0, in, 0);
    release(in);
    if (FAILED(hr)) { LOGW("stream: decoder input type %#lx", hr); mf_decoder_destroy(d); return nullptr; }
    decoder_output_type(d);
    d->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    d->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return d;
}

extern "C" void mf_decoder_destroy(mf_decoder *d) {
    if (!d) return;
    release(d->mft);
    delete d;
}

extern "C" bool mf_decoder_decode(mf_decoder *d, const uint8_t *data, size_t size, mf_frame_fn cb, void *ctx) {
    if (!d || !d->mft) return false;
    IMFMediaBuffer *buf = nullptr;
    IMFSample *s = nullptr;
    MFCreateMemoryBuffer((DWORD)size, &buf);
    BYTE *dst;
    buf->Lock(&dst, nullptr, nullptr);
    memcpy(dst, data, size);
    buf->Unlock();
    buf->SetCurrentLength((DWORD)size);
    MFCreateSample(&s);
    s->AddBuffer(buf);
    HRESULT hr = d->mft->ProcessInput(0, s, 0);
    release(s);
    release(buf);
    if (FAILED(hr) && hr != MF_E_NOTACCEPTING) { LOGW("stream: decoder input %#lx", hr); return false; }
    for (;;) {
        if (!d->have_type && !decoder_output_type(d)) return true;
        MFT_OUTPUT_DATA_BUFFER ob = {};
        IMFSample *os = nullptr;
        IMFMediaBuffer *ob_buf = nullptr;
        MFCreateSample(&os);
        MFCreateMemoryBuffer(d->out_size, &ob_buf);
        os->AddBuffer(ob_buf);
        ob.pSample = os;
        DWORD status = 0;
        hr = d->mft->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            release(ob_buf); release(os);
            d->have_type = false;
            continue;
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) { release(ob_buf); release(os); return true; }
        if (FAILED(hr)) { release(ob_buf); release(os); LOGW("stream: decoder output %#lx", hr); return false; }
        IMF2DBuffer *b2 = nullptr;
        BYTE *p = nullptr;
        LONG pitch = d->pitch;
        bool locked2d = SUCCEEDED(ob_buf->QueryInterface(IID_PPV_ARGS(&b2))) && SUCCEEDED(b2->Lock2D(&p, &pitch));
        DWORD len = 0;
        if (!locked2d) ob_buf->Lock(&p, nullptr, &len);
        if (p && pitch > 0) {
            // NV12: the UV plane follows the Y plane, whose height is padded
            // to a multiple of 16 rows.
            int ah = (d->h + 15) & ~15;
            if (!locked2d && len < (DWORD)(pitch * ah * 3 / 2)) ah = d->h;
            cb(ctx, p, p + (size_t)pitch * ah, (int)pitch, d->w, d->h);
        }
        if (locked2d) b2->Unlock2D();
        else ob_buf->Unlock();
        release(b2);
        release(ob_buf);
        release(os);
    }
}
