// H.264 and AAC through the decoders that come with Windows (Media Foundation transforms, on the processor).
// mfplat.dll is loaded when the first movie opens, since the N editions of Windows do not have it.
#ifdef _WIN32
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <stdlib.h>
#include <string.h>

#include "media.h"
#include "platform/platform.h"
#include "runtime32.h"

DEFINE_GUID(H264_DECODER, 0x62CE7E72, 0x4C71, 0x4D20, 0xB1, 0x5D, 0x45, 0x28, 0x31, 0xA8, 0x7D, 0x9D);
DEFINE_GUID(AAC_DECODER, 0x32D186A7, 0x218F, 0x4C75, 0x88, 0x76, 0xDD, 0x77, 0x27, 0x3A, 0x89, 0x99);

static HRESULT(WINAPI *mf_startup)(ULONG, DWORD);
static HRESULT(WINAPI *mf_type)(IMFMediaType **);
static HRESULT(WINAPI *mf_sample)(IMFSample **);
static HRESULT(WINAPI *mf_buffer)(DWORD, IMFMediaBuffer **);

struct Media {
    MediaFormat f;
    IMFTransform *mft;
    IMFSample *out;                          // reused for every output
    IMFMediaBuffer *out_buf;
    DWORD out_cap;
    int stride, rows, x, y;                  // the decoder's picture, and where the visible part starts in it
    int config_sent;
};

static void com_init(void) {                 // each host thread that decodes; the thread keeps it until it ends
    static __thread int done;
    if (!done) CoInitializeEx(NULL, COINIT_MULTITHREADED);
    done = 1;
}

static IMFTransform *create(int kind) {
    IMFTransform *t = NULL;
    CoCreateInstance(kind == MEDIA_H264 ? &H264_DECODER : &AAC_DECODER, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform,
                     (void **)&t);
    return t;
}

static int probe;                            // 1 available, -1 not
static void probe_thread(void *arg) {
    (void)arg;
    com_init();
    HMODULE h = LoadLibraryExW(L"mfplat.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    probe = -1;
    if (h) {
        mf_startup = (void *)GetProcAddress(h, "MFStartup");
        mf_type = (void *)GetProcAddress(h, "MFCreateMediaType");
        mf_sample = (void *)GetProcAddress(h, "MFCreateSample");
        mf_buffer = (void *)GetProcAddress(h, "MFCreateMemoryBuffer");
    }
    if (mf_startup && mf_type && mf_sample && mf_buffer && SUCCEEDED(mf_startup(MF_VERSION, MFSTARTUP_LITE))) {
        IMFTransform *v = create(MEDIA_H264), *a = create(MEDIA_AAC);
        if (v && a) probe = 1;
        if (v) IMFTransform_Release(v);
        if (a) IMFTransform_Release(a);
    }
    if (probe < 0) rt32_log("movie: this Windows has no H.264 and AAC decoders (the Media Feature Pack): movies are skipped");
}
int media_available(void) {
    static PlatMutex lock = PLAT_MUTEX_INIT;
    plat_mutex_lock(&lock);
    if (!probe) {                            // on a thread of its own: the caller's COM state is left alone
        PlatThread *t = plat_thread_new(probe_thread, NULL, "media");
        if (t) plat_thread_join(t);
    }
    plat_mutex_unlock(&lock);
    return probe > 0;
}

static HRESULT set_input(Media *m) {
    IMFMediaType *t;
    HRESULT hr = mf_type(&t);
    if (FAILED(hr)) return hr;
    const MediaFormat *f = &m->f;
    if (f->kind == MEDIA_H264) {
        IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
        IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
        IMFMediaType_SetUINT64(t, &MF_MT_FRAME_SIZE, (UINT64)f->width << 32 | (UINT32)f->height);
        IMFMediaType_SetUINT32(t, &MF_MT_INTERLACE_MODE, MFVideoInterlace_MixedInterlaceOrProgressive);
    } else {
        // What follows the WAVEFORMATEX of a HEAACWAVEINFO (payload type 0: raw frames), then the AudioSpecificConfig.
        uint8_t user[12 + sizeof f->config] = {0};
        user[2] = 0xFE;                      // the profile and level are not stated
        memcpy(user + 12, f->config, (size_t)f->config_size);
        IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
        IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, &MFAudioFormat_AAC);
        IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)f->rate);
        IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_NUM_CHANNELS, (UINT32)f->channels);
        IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        IMFMediaType_SetUINT32(t, &MF_MT_AAC_PAYLOAD_TYPE, 0);
        IMFMediaType_SetBlob(t, &MF_MT_USER_DATA, user, 12 + (UINT32)f->config_size);
    }
    hr = IMFTransform_SetInputType(m->mft, 0, t, 0);
    IMFMediaType_Release(t);
    return hr;
}

// Picks NV12 or 16-bit samples among what the decoder offers, and learns the picture's layout. Again after the decoder
// has seen the stream's own header.
static HRESULT set_output(Media *m) {
    const GUID *want = m->f.kind == MEDIA_H264 ? &MFVideoFormat_NV12 : &MFAudioFormat_PCM;
    for (DWORD i = 0;; i++) {
        IMFMediaType *t;
        HRESULT hr = IMFTransform_GetOutputAvailableType(m->mft, 0, i, &t);
        if (FAILED(hr)) return hr;
        GUID sub = {0};
        IMFMediaType_GetGUID(t, &MF_MT_SUBTYPE, &sub);
        UINT32 bits = 16;
        if (m->f.kind == MEDIA_AAC) IMFMediaType_GetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
        if (!IsEqualGUID(&sub, want) || bits != 16) {
            IMFMediaType_Release(t);
            continue;
        }
        hr = IMFTransform_SetOutputType(m->mft, 0, t, 0);
        if (m->f.kind == MEDIA_H264) {
            UINT64 size = (UINT64)m->f.width << 32 | (UINT32)m->f.height;
            UINT32 stride = 0, got = 0;
            MFVideoArea a = {0};
            IMFMediaType_GetUINT64(t, &MF_MT_FRAME_SIZE, &size);
            m->stride = (int)(size >> 32), m->rows = (int)(uint32_t)size;
            if (SUCCEEDED(IMFMediaType_GetUINT32(t, &MF_MT_DEFAULT_STRIDE, &stride)) && (INT32)stride > 0)
                m->stride = (int)stride;
            m->x = m->y = 0;
            if (SUCCEEDED(IMFMediaType_GetBlob(t, &MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&a, sizeof a, &got)) &&
                got == sizeof a)
                m->x = a.OffsetX.value & ~1, m->y = a.OffsetY.value & ~1;
        }
        IMFMediaType_Release(t);
        if (FAILED(hr)) return hr;
        MFT_OUTPUT_STREAM_INFO info = {0};
        hr = IMFTransform_GetOutputStreamInfo(m->mft, 0, &info);
        if (FAILED(hr)) return hr;
        if (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) return E_NOTIMPL;
        if (m->out && info.cbSize <= m->out_cap) return S_OK;
        if (m->out) IMFSample_Release(m->out);
        if (m->out_buf) IMFMediaBuffer_Release(m->out_buf);
        m->out = NULL, m->out_buf = NULL, m->out_cap = info.cbSize;
        if (FAILED(hr = mf_sample(&m->out)) || FAILED(hr = mf_buffer(info.cbSize, &m->out_buf))) return hr;
        return IMFSample_AddBuffer(m->out, m->out_buf);
    }
}

Media *media_open(const MediaFormat *f) {
    com_init();
    Media *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->f = *f;
    HRESULT hr = E_FAIL;
    m->mft = create(f->kind);
    IMFAttributes *a = NULL;
    if (m->mft && f->kind == MEDIA_H264 && SUCCEEDED(IMFTransform_GetAttributes(m->mft, &a))) {
        IMFAttributes_SetUINT32(a, &MF_LOW_LATENCY, TRUE);                   // each picture as soon as its turn has come
        IMFAttributes_Release(a);
    }
    if (m->mft && SUCCEEDED(hr = set_input(m)) && SUCCEEDED(hr = set_output(m))) {
        IMFTransform_ProcessMessage(m->mft, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        IMFTransform_ProcessMessage(m->mft, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return m;
    }
    rt32_log("movie: the %s decoder does not open (%#lx)", f->kind == MEDIA_H264 ? "H.264" : "AAC", (unsigned long)hr);
    media_close(m);
    return NULL;
}

void media_close(Media *m) {
    if (!m) return;
    if (m->out) IMFSample_Release(m->out);
    if (m->out_buf) IMFMediaBuffer_Release(m->out_buf);
    if (m->mft) IMFTransform_Release(m->mft);
    free(m);
}

int media_send(Media *m, const uint8_t *data, int size, int64_t time) {
    int before = m->f.kind == MEDIA_H264 && !m->config_sent ? m->f.config_size : 0;
    IMFSample *s = NULL;
    IMFMediaBuffer *b = NULL;
    BYTE *p;
    HRESULT hr = mf_sample(&s);
    if (SUCCEEDED(hr)) hr = mf_buffer((DWORD)(before + size), &b);
    if (SUCCEEDED(hr)) hr = IMFMediaBuffer_Lock(b, &p, NULL, NULL);
    if (SUCCEEDED(hr)) {
        memcpy(p, m->f.config, (size_t)before);
        memcpy(p + before, data, (size_t)size);
        IMFMediaBuffer_Unlock(b);
        IMFMediaBuffer_SetCurrentLength(b, (DWORD)(before + size));
        IMFSample_AddBuffer(s, b);
        IMFSample_SetSampleTime(s, time * 10);
        hr = IMFTransform_ProcessInput(m->mft, 0, s, 0);
        m->config_sent = 1;
    }
    if (b) IMFMediaBuffer_Release(b);
    if (s) IMFSample_Release(s);
    return SUCCEEDED(hr);
}

void media_drain(Media *m) {
    IMFTransform_ProcessMessage(m->mft, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    IMFTransform_ProcessMessage(m->mft, MFT_MESSAGE_COMMAND_DRAIN, 0);
}

int media_receive(Media *m, uint8_t *dst, int capacity, int64_t *time) {
    for (int tries = 0; tries < 8; tries++) {
        MFT_OUTPUT_DATA_BUFFER o = {.pSample = m->out};
        DWORD status = 0;
        IMFMediaBuffer_SetCurrentLength(m->out_buf, 0);
        HRESULT hr = IMFTransform_ProcessOutput(m->mft, 0, 1, &o, &status);
        if (o.pEvents) IMFCollection_Release(o.pEvents);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return 0;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (FAILED(set_output(m))) return -1;
            continue;
        }
        if (FAILED(hr)) return -1;
        LONGLONG t = 0;
        BYTE *p;
        DWORD n = 0;
        int bytes = -1;
        IMFSample_GetSampleTime(m->out, &t);
        *time = t / 10;
        if (FAILED(IMFMediaBuffer_Lock(m->out_buf, &p, NULL, &n))) return -1;
        if (m->f.kind == MEDIA_AAC) {
            if ((int)n <= capacity) memcpy(dst, p, n), bytes = (int)n;
        } else {
            int w = m->f.width, h = m->f.height;
            if (w * h * 3 / 2 <= capacity && m->x + w <= m->stride && m->y + h <= m->rows &&
                (uint64_t)m->stride * (unsigned)m->rows * 3 / 2 <= n) {
                const uint8_t *luma = p + (size_t)m->y * m->stride + m->x;
                const uint8_t *chroma = p + (size_t)(m->rows + m->y / 2) * m->stride + m->x;
                for (int y = 0; y < h; y++) memcpy(dst + (size_t)y * w, luma + (size_t)y * m->stride, (size_t)w);
                for (int y = 0; y < h / 2; y++)
                    memcpy(dst + (size_t)(h + y) * w, chroma + (size_t)y * m->stride, (size_t)w);
                bytes = w * h * 3 / 2;
            }
        }
        IMFMediaBuffer_Unlock(m->out_buf);
        if (bytes) return bytes;             // an empty block of samples: ask again
    }
    return -1;
}
#endif
