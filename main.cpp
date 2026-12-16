// Aura Edge - music-reactive screen-edge glow for Windows.
// Native Win32 + Direct3D 11 + DirectComposition (GPU drawn, click-through, always on top).
// Audio: WASAPI loopback of the default output, any layout: stereo, 5.1, 7.1, Dolby Atmos 7.1.4.
// Each speaker channel lights the screen edge on its side (left/right/top/bottom).
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#undef WINVER
#define WINVER 0x0A00
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1.h>
#include <dcomp.h>
#include <d3dcompiler.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include <string>
#include <complex>
#include <cmath>
#include <cstdint>
#include <algorithm>
#include <random>
#include <cstdio>
#include <cwchar>

template <class T> static void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }
static double NowSec() {
    static LARGE_INTEGER f = {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
static float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static std::mt19937 g_rng{ (unsigned)GetTickCount() };
static float frand() { return std::uniform_real_distribution<float>(0.f, 1.f)(g_rng); }
static int irand(int n) { return n <= 1 ? 0 : (int)(g_rng() % (unsigned)n); }

static std::wstring g_dir, g_ini, g_log;
static void Log(const char* fmt, ...) {
    if (g_log.empty()) return;
    FILE* f = _wfopen(g_log.c_str(), L"a");
    if (!f) return;
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f); fclose(f);
}

// =====================================================================================
// Audio engine: loopback capture + FFT analysis on its own thread
// =====================================================================================
struct AudioFrame {
    float bands[5] = {};   // sub/bass, low-mid, mid, high, air  (0..1, auto-gained)
    float spec[64] = {};   // log spectrum 40 Hz .. 16 kHz (0..1)
    float edge[4] = {};    // L T R B relative channel energy (0..1)
    float level = 0, pan = 0;
    int beatCount = 0; float beatStrength = 0;
    int dropCount = 0, songCount = 0;
    float bpm = 0;
    int channels = 0; unsigned mask = 0; int sampleRate = 0;
    bool silent = true; bool deviceOk = false;
};

static void SpeakerWeights(unsigned spk, int nch, float w[4]) { // L T R B
    w[0] = w[1] = w[2] = w[3] = 0;
    bool st = nch <= 2;
    switch (spk) {
    case 0x1: w[0] = 1; break;                                 // front left
    case 0x2: w[2] = 1; break;                                 // front right
    case 0x4: w[1] = .8f; w[0] = .2f; w[2] = .2f; break;       // centre
    case 0x8: w[3] = 1; break;                                 // LFE / subwoofer
    case 0x10: w[0] = .5f; w[3] = 1; break;                    // back left
    case 0x20: w[2] = .5f; w[3] = 1; break;                    // back right
    case 0x40: w[0] = .6f; w[1] = .6f; break;
    case 0x80: w[2] = .6f; w[1] = .6f; break;
    case 0x100: w[3] = 1; break;                               // back centre
    case 0x200: w[0] = 1; break;                               // side left
    case 0x400: w[2] = 1; break;                               // side right
    case 0x800: w[1] = 1; break;                               // top centre
    case 0x1000: w[1] = 1; w[0] = .4f; break;                  // top front left  (Atmos height)
    case 0x2000: w[1] = 1; break;
    case 0x4000: w[1] = 1; w[2] = .4f; break;
    case 0x8000: w[1] = .7f; w[0] = .5f; w[3] = .3f; break;    // top back left
    case 0x10000: w[1] = .7f; w[3] = .4f; break;
    case 0x20000: w[1] = .7f; w[2] = .5f; w[3] = .3f; break;
    default: w[0] = w[1] = w[2] = w[3] = .25f;
    }
    (void)st;
}

class AudioEngine {
public:
    void start() { th = std::thread([this] { threadMain(); }); }
    void stop() { run = false; if (th.joinable()) th.join(); }
    AudioFrame get() { std::lock_guard<std::mutex> l(mx); return shared; }
    // offline test renderer: analyse float samples from a file instead of the speakers
    void offlineInit(int rate, int ch) {
        sr = rate; channels = std::max(1, std::min(ch, 32)); bits = 32; isFloat = true; block = channels * 4;
        mask = channels == 1 ? 0x4 : channels == 2 ? 0x3 : channels == 6 ? 0x3F : channels == 8 ? 0x63F : 0;
        int c = 0;
        for (int b = 0; b < 32 && c < channels; b++) if (mask & (1u << b)) SpeakerWeights(1u << b, channels, chW[c++]);
        for (; c < channels; c++) SpeakerWeights(0, channels, chW[c]);
        if (channels == 1) for (int k = 0; k < 4; k++) chW[0][k] = 1;
        initFFT();
        st.deviceOk = true; st.channels = channels; st.mask = mask; st.sampleRate = sr;
    }
    void offlineFeed(const float* data, int frames) { feed((const BYTE*)data, (UINT32)frames, data == nullptr); }

private:
    static const int N = 1024, HOP = 512;
    std::thread th; std::atomic<bool> run{ true }; std::mutex mx; AudioFrame shared;
    float ring[N] = {}; int ringPos = 0, hopCount = 0;
    double hopSum = 0; double chSum[32] = {}; float chW[32][4] = {};
    int sr = 48000, channels = 2, bits = 32, block = 8; unsigned mask = 3; bool isFloat = true;
    float win[N]; std::complex<float> buf[N]; std::complex<float> tw[N / 2]; int rev[N];
    float bandPeak[5] = { .01f, .01f, .01f, .01f, .01f };
    float specPeakDb = -30.f, levelPeak = 0.01f;
    float bassHist[96] = {}; int bassHistN = 0, bassHistPos = 0; float prevBass = 0;
    double clock = 0, lastBeat = -10, lastDrop = -100; float silentFor = 10.f;
    float intervals[16] = {}; int nIv = 0, ivPos = 0;
    float shortE = 0, longE = 0;
    AudioFrame st;

    void initFFT() {
        const float PI = 3.14159265358979f;
        for (int i = 0; i < N; i++) win[i] = 0.5f - 0.5f * cosf(2 * PI * i / (N - 1));
        for (int k = 0; k < N / 2; k++) tw[k] = std::polar(1.f, -2 * PI * k / N);
        int lg = 0; while ((1 << lg) < N) lg++;
        for (int i = 0; i < N; i++) { int r = 0; for (int b = 0; b < lg; b++) if (i & (1 << b)) r |= 1 << (lg - 1 - b); rev[i] = r; }
    }

    void publish() { std::lock_guard<std::mutex> l(mx); shared = st; }

    void threadMain() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        initFFT();
        while (run) {
            if (!session()) {
                st.deviceOk = false; st.silent = true; st.level = 0;
                for (auto& b : st.bands) b = 0;
                for (auto& s : st.spec) s = 0;
                publish();
                for (int i = 0; i < 10 && run; i++) Sleep(100);
            }
        }
        CoUninitialize();
    }

    bool session() {
        IMMDeviceEnumerator* en = nullptr; IMMDevice* dev = nullptr; IAudioClient* ac = nullptr;
        IAudioCaptureClient* cap = nullptr; WAVEFORMATEX* wf = nullptr; LPWSTR devId = nullptr;
        bool ok = false;
        do {
            if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en))) break;
            if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) break;
            dev->GetId(&devId);
            if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&ac))) break;
            if (FAILED(ac->GetMixFormat(&wf))) break;
            channels = std::min<int>(wf->nChannels, 32); sr = wf->nSamplesPerSec; bits = wf->wBitsPerSample; block = wf->nBlockAlign;
            isFloat = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT; mask = 0;
            if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
                auto ex = (WAVEFORMATEXTENSIBLE*)wf;
                mask = ex->dwChannelMask;
                isFloat = ex->SubFormat.Data1 == 3;
            }
            if (!mask) mask = channels == 1 ? 0x4 : channels == 2 ? 0x3 : channels == 6 ? 0x3F : channels == 8 ? 0x63F : 0;
            { // channel -> edge weights
                unsigned m = mask; int c = 0;
                for (int b = 0; b < 32 && c < channels; b++) if (m & (1u << b)) SpeakerWeights(1u << b, channels, chW[c++]);
                for (; c < channels; c++) SpeakerWeights(0, channels, chW[c]);
                if (channels == 1) for (int k = 0; k < 4; k++) chW[0][k] = 1;
            }
            if (FAILED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000, 0, wf, nullptr))) break;
            if (FAILED(ac->GetService(__uuidof(IAudioCaptureClient), (void**)&cap))) break;
            if (FAILED(ac->Start())) break;
            st.deviceOk = true; st.channels = channels; st.mask = mask; st.sampleRate = sr;
            Log("audio: %d ch, mask 0x%X, %d Hz, %d bit, float=%d", channels, mask, sr, bits, (int)isFloat);
            ok = true;
            double lastData = NowSec(), lastFeed = NowSec(), lastCheck = NowSec();
            while (run) {
                Sleep(8);
                UINT32 pk = 0; bool err = false, got = false;
                if (FAILED(cap->GetNextPacketSize(&pk))) break;
                while (pk) {
                    BYTE* data = nullptr; UINT32 frames = 0; DWORD flags = 0;
                    if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) { err = true; break; }
                    feed(data, frames, (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0);
                    cap->ReleaseBuffer(frames); got = true;
                    if (FAILED(cap->GetNextPacketSize(&pk))) { err = true; break; }
                }
                if (err) break;
                double now = NowSec();
                if (got) { lastData = now; lastFeed = now; }
                else if (now - lastData > 0.06) { // nothing playing: feed silence at real-time rate
                    int frames = (int)std::min((now - lastFeed) * sr, (double)sr * 0.1);
                    if (frames > 0) { feed(nullptr, frames, true); lastFeed = now; }
                }
                if (now - lastCheck > 2.0) { // default output changed? (e.g. headphones plugged)
                    lastCheck = now;
                    IMMDevice* d2 = nullptr; LPWSTR id2 = nullptr; bool changed = false;
                    if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &d2))) {
                        d2->GetId(&id2);
                        if (id2 && devId && wcscmp(id2, devId) != 0) changed = true;
                        if (id2) CoTaskMemFree(id2);
                        d2->Release();
                    }
                    if (changed) { Log("audio: default device changed"); break; }
                }
            }
            ac->Stop();
        } while (false);
        if (wf) CoTaskMemFree(wf);
        if (devId) CoTaskMemFree(devId);
        SafeRelease(cap); SafeRelease(ac); SafeRelease(dev); SafeRelease(en);
        return ok;
    }

    float sampleAt(const BYTE* p, int c) {
        int bps = bits / 8;
        const BYTE* s = p + c * bps;
        if (isFloat) return bps == 8 ? (float)*(const double*)s : *(const float*)s;
        if (bps == 2) return *(const int16_t*)s / 32768.f;
        if (bps == 3) { int v = (s[0] << 8) | (s[1] << 16) | (s[2] << 24); return (v >> 8) / 8388608.f; }
        if (bps == 4) return *(const int32_t*)s / 2147483648.f;
        return 0.f;
    }

    void feed(const BYTE* data, UINT32 frames, bool silent) {
        for (UINT32 f = 0; f < frames; f++) {
            float mono = 0;
            if (!silent && data) {
                const BYTE* p = data + (size_t)f * block;
                for (int c = 0; c < channels; c++) { float v = sampleAt(p, c); mono += v; chSum[c] += (double)v * v; }
                mono /= channels;
            }
            ring[ringPos] = mono; ringPos = (ringPos + 1) & (N - 1);
            hopSum += (double)mono * mono;
            if (++hopCount >= HOP) { processHop(); hopCount = 0; hopSum = 0; for (int c = 0; c < channels; c++) chSum[c] = 0; }
        }
    }

    void processHop() {
        float hopSec = (float)HOP / sr; clock += hopSec;
        for (int i = 0; i < N; i++) buf[rev[i]] = std::complex<float>(ring[(ringPos + i) & (N - 1)] * win[i], 0.f);
        for (int len = 2; len <= N; len <<= 1) {
            int half = len >> 1, step = N / len;
            for (int i = 0; i < N; i += len)
                for (int j = 0; j < half; j++) {
                    auto u = buf[i + j]; auto v = buf[i + j + half] * tw[j * step];
                    buf[i + j] = u + v; buf[i + j + half] = u - v;
                }
        }
        static float mag[N / 2];
        for (int k = 0; k < N / 2; k++) mag[k] = std::abs(buf[k]) * (4.0f / N);
        float hz = (float)sr / N;

        float rms = (float)sqrt(hopSum / HOP);
        bool silent = rms < 2.5e-4f;
        float decay = expf(-hopSec / 8.f);

        // ---- bands
        static const float edges[6] = { 30, 160, 600, 2500, 7000, 16000 };
        float raw[5];
        for (int b = 0; b < 5; b++) {
            int lo = std::max(1, (int)(edges[b] / hz)), hi = std::min(N / 2 - 1, std::max(lo, (int)(edges[b + 1] / hz)));
            double s = 0; for (int k = lo; k <= hi; k++) s += (double)mag[k] * mag[k];
            raw[b] = (float)sqrt(s);
            bandPeak[b] = std::max({ raw[b], bandPeak[b] * decay, 0.002f });
            float v = raw[b] / bandPeak[b];
            st.bands[b] = silent ? 0.f : clampf(powf(v, 1.4f), 0, 1);
        }
        // ---- level
        levelPeak = std::max({ rms, levelPeak * decay, 0.003f });
        st.level = silent ? 0.f : clampf(powf(rms / levelPeak, 0.9f), 0, 1);
        st.silent = silent;
        // ---- log spectrum (with +3 dB/octave tilt so highs are visible)
        float maxDb = -120;
        float db[64];
        for (int i = 0; i < 64; i++) {
            float f0 = 40.f * powf(400.f, i / 64.f), f1 = 40.f * powf(400.f, (i + 1) / 64.f);
            float k0 = f0 / hz, k1 = f1 / hz, m;
            if (k1 - k0 < 1.f) {
                float kc = (k0 + k1) * .5f; int ki = std::min((int)kc, N / 2 - 2); float fr = kc - ki;
                m = mag[ki] * (1 - fr) + mag[ki + 1] * fr;
            } else {
                m = 0; for (int k = (int)k0; k <= std::min((int)k1, N / 2 - 1); k++) m = std::max(m, mag[k]);
            }
            float fc = sqrtf(f0 * f1);
            db[i] = 20.f * log10f(m + 1e-7f) + 3.f * log2f(fc / 1000.f);
            maxDb = std::max(maxDb, db[i]);
        }
        specPeakDb = std::max(maxDb, specPeakDb - hopSec * 4.f);
        specPeakDb = std::max(specPeakDb, -70.f);
        for (int i = 0; i < 64; i++) st.spec[i] = silent ? 0.f : clampf((db[i] - (specPeakDb - 45.f)) / 45.f, 0, 1);

        // ---- beat detection (bass energy vs. recent average)
        float bassE = raw[0] * raw[0];
        float mean = 0; for (int i = 0; i < bassHistN; i++) mean += bassHist[i];
        mean = bassHistN ? mean / bassHistN : bassE;
        if (!silent && bassHistN > 20 && bassE > 1.4f * mean && bassE > prevBass && bassE > 1e-6f &&
            clock - lastBeat > 0.27 && st.bands[0] > 0.3f) {
            float iv = (float)(clock - lastBeat);
            if (iv > 0.27f && iv < 1.5f) { intervals[ivPos] = iv; ivPos = (ivPos + 1) % 16; nIv = std::min(nIv + 1, 16); }
            lastBeat = clock;
            st.beatCount++;
            st.beatStrength = clampf((bassE / std::max(mean, 1e-9f) - 1.f) / 1.5f, 0.35f, 1.f);
            if (nIv >= 4) {
                float tmp[16]; std::copy(intervals, intervals + nIv, tmp);
                std::nth_element(tmp, tmp + nIv / 2, tmp + nIv);
                float bpm = 60.f / tmp[nIv / 2];
                while (bpm < 80) bpm *= 2;
                while (bpm > 180) bpm /= 2;
                st.bpm = bpm;
            }
        }
        prevBass = bassE;
        bassHist[bassHistPos] = bassE; bassHistPos = (bassHistPos + 1) % 96; bassHistN = std::min(bassHistN + 1, 96);

        // ---- drops and song changes
        shortE += (rms - shortE) * (1 - expf(-hopSec / 0.35f));
        longE += (rms - longE) * (1 - expf(-hopSec / 6.f));
        if (!silent && shortE > 1.7f * longE && shortE > 0.01f && clock - lastDrop > 10) { st.dropCount++; lastDrop = clock; }
        if (silent) silentFor += hopSec;
        else { if (silentFor > 1.2f) st.songCount++; silentFor = 0; }

        // ---- spatial: per-channel energy -> screen edges (surround / Dolby layouts)
        float e[4] = {}, ws[4] = {};
        for (int c = 0; c < channels; c++) {
            float r = (float)sqrt(chSum[c] / HOP);
            for (int k = 0; k < 4; k++) { e[k] += chW[c][k] * r; ws[k] += chW[c][k]; }
        }
        for (int k = 0; k < 4; k++) e[k] = ws[k] > 0 ? e[k] / ws[k] : 0;
        if (channels <= 2) { // stereo: top follows highs, bottom follows bass
            float avg = (e[0] + e[2]) * .5f;
            float tot = st.bands[0] + st.bands[3] + st.bands[4] + 1e-3f;
            float bs = st.bands[0] / tot, hs = 1.f - bs;
            e[1] = avg * (0.55f + 0.6f * hs); e[3] = avg * (0.55f + 0.6f * bs);
        }
        float mxE = std::max(std::max(e[0], e[1]), std::max(e[2], e[3]));
        for (int k = 0; k < 4; k++) {
            float rel = mxE > 1e-6f ? e[k] / mxE : 0.f;
            st.edge[k] = silent ? 0.f : powf(rel, channels > 2 ? 2.f : 4.f);
        }
        st.pan = silent ? 0.f : clampf((e[2] - e[0]) / (e[0] + e[2] + 1e-6f) * 4.f, -1, 1);
        publish();
    }
};

// =====================================================================================
// Effects, palettes, settings
// =====================================================================================
static const wchar_t* kEffects[] = {
    L"Aurora Drift", L"Lo-fi Breath", L"Neon Pulse", L"Bass Shockwave", L"Spark Rush", L"Comet Chase",
    L"Velvet Night", L"Ember Hearth", L"Ocean Tide", L"Heartbeat", L"Liquid Plasma", L"Starlight",
    L"Northern Lights", L"Golden Hour", L"Thunder", L"Zen Focus", L"Surround Stage", L"Corner Bloom",
    L"Fireflies", L"Rainy Window", L"Liquid Silk", L"Candlelight", L"Euphoria", L"Deep Space" };
static const int NFX = 24;

struct Pal { const wchar_t* name; unsigned c[4]; };
static const Pal kPals[] = {
    { L"Pastel Dream", { 0xFFB3C7, 0xB5A8FF, 0x9FE6FF, 0xFFE3A3 } },
    { L"Neon Night",   { 0xFF2FD0, 0x7A2BFF, 0x00E5FF, 0x39FF88 } },
    { L"Sunset",       { 0xFF6B4A, 0xFFB547, 0xFF3D7F, 0x8A3FFC } },
    { L"Ocean",        { 0x00C2FF, 0x0066FF, 0x00FFC8, 0x5B6CFF } },
    { L"Ember",        { 0xB3001B, 0xFF4500, 0xFF8C1A, 0xFFD27A } },
    { L"Forest",       { 0x3DDC84, 0xB8F26B, 0x1FA37A, 0xFFE08A } },
    { L"Candy",        { 0xFF7AC6, 0xFFD166, 0x7CF2FF, 0xC38BFF } },
    { L"Cyberpunk",    { 0xFCEE09, 0xFF003C, 0x00F0FF, 0x8C1EFF } },
    { L"Vaporwave",    { 0xFF71CE, 0x01CDFE, 0x05FFA1, 0xB967FF } },
    { L"Moonlight",    { 0xDDE6FF, 0x8FA6FF, 0xB9A3FF, 0xF4F0FF } },
    { L"Aurora",       { 0x3DFFB0, 0x3D9BFF, 0xB34DFF, 0xFF5FA2 } },
    { L"Rose",         { 0xFF1F4B, 0xFF6B8A, 0xFFB3C1, 0xB3001B } },
    { L"Storm",        { 0x9FB4FF, 0x5865F2, 0xC9D6FF, 0x7A5CFF } },
    { L"Warm Lamp",    { 0xFFB070, 0xFFD8A8, 0xFF8A5C, 0xFFE9C9 } },
    { L"Velvet",       { 0x6A58D6, 0xB49BF2, 0x8C76E6, 0xE2D4FF } },
    { L"Golden",       { 0xFFC77A, 0xFF9E5E, 0xFFE0B0, 0xF2A65A } },
    { L"Rain",         { 0x8FB2D8, 0x6A8DB8, 0xC4D8EE, 0x9CC0E4 } },
    { L"Silk",         { 0xF7B8D2, 0xC9AAF2, 0xFFE4EE, 0xAEC8F7 } },
    { L"Candle",       { 0xFF9A3C, 0xFFC46B, 0xFF7A2A, 0xFFE2A8 } },
    { L"Nebula",       { 0x4A39B8, 0x8A4FD0, 0x3A7FE0, 0xD08BEA } },
    { L"Firefly",      { 0xE8FF8A, 0xFFD36B, 0xA8FFB8, 0xFFF2B0 } },
};
static const int NPAL = sizeof(kPals) / sizeof(kPals[0]);
static const int kEffectPal[NFX] = { 10, 13, 1, 7, 6, 8, 14, 4, 3, 11, 8, 9, 10, 15, 12, 5, 2, 6, 20, 16, 17, 18, 2, 19 };

// Menu layout of effects, grouped by mood
struct FxGroup { const wchar_t* name; int ids[8]; int n; };
static const FxGroup kGroups[] = {
    { L"Cozy",            { 1, 7, 21, 13, 9, 15 }, 6 },
    { L"Dreamy",          { 0, 12, 6, 20, 8, 10, 23 }, 7 },
    { L"Sparkle",         { 11, 18, 19, 4, 5, 17 }, 6 },
    { L"Energy",          { 2, 3, 14, 22 }, 4 },
    { L"Spatial / Dolby", { 16 }, 1 },
};
static const std::vector<int> kPools[] = {
    { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23 },
    { 1, 7, 9, 13, 15, 21, 6 },
    { 0, 1, 6, 8, 12, 15, 19, 20, 23 },
    { 2, 3, 4, 5, 10, 14, 17, 22 },
    { 4, 5, 11, 17, 18, 19, 22 },
};
static const wchar_t* kPoolNames[] = { L"Everything", L"Cozy", L"Chill", L"Energy", L"Sparkle" };

static const float kBright[] = { .25f, .5f, .75f, 1.f, 1.25f, 1.5f, 2.f };
static const wchar_t* kBrightN[] = { L"25%", L"50%", L"75%", L"100%", L"125%", L"150%", L"200%" };
static const float kThick[] = { .02f, .035f, .05f, .075f, .11f };
static const wchar_t* kThickN[] = { L"Hairline", L"Slim", L"Normal", L"Wide", L"Huge" };
static const float kSpeed[] = { .4f, .7f, 1.f, 1.5f, 2.3f };
static const wchar_t* kSpeedN[] = { L"Lazy", L"Slow", L"Normal", L"Fast", L"Hyper" };
static const float kSens[] = { .6f, .85f, 1.f, 1.35f, 1.8f };
static const wchar_t* kSensN[] = { L"Low", L"Gentle", L"Normal", L"High", L"Max" };
static const float kSpatial[] = { 0.f, .35f, .7f, 1.f };
static const wchar_t* kSpatialN[] = { L"Off", L"Light", L"Strong", L"Full (cinema)" };
static const float kSoft[] = { .7f, 1.f, 1.4f, 1.9f };
static const wchar_t* kSoftN[] = { L"Crisp", L"Soft", L"Dreamy", L"Cloud" };
static const float kSat[] = { .5f, .8f, 1.f, 1.25f };
static const wchar_t* kSatN[] = { L"Muted", L"Calm", L"Normal", L"Vivid" };
static const float kQual[] = { .33f, .5f, .75f };
static const wchar_t* kQualN[] = { L"Eco (lightest)", L"Balanced", L"Sharp" };
static const float kFps[] = { 30, 60, 120 };
static const wchar_t* kFpsN[] = { L"30 fps (lightest)", L"60 fps", L"120 fps" };
static const float kCorner[] = { 0, 16, 36 };
static const wchar_t* kCornerN[] = { L"Square", L"Soft corners", L"Round corners" };
static const wchar_t* kIdleN[] = { L"Fade out", L"Dim breathing", L"Keep full glow" };
static const wchar_t* kPalChgN[] = { L"Never", L"On drops", L"Every 16 beats", L"Every 30 seconds", L"Each new song" };
static const wchar_t* kSideN[] = { L"Left", L"Top", L"Right", L"Bottom" };

struct Settings {
    int enabled = 1, effect = 0, palette = -1; // palette: -1 effect default, -2 random generated, >=0 fixed
    int autoDJ = 0, djPool = 0, palChange = 1, idle = 1, hideFS = 1, safe = 0, allMon = 1, sides = 15;
    float bright = .75f, thick = .035f, speed = 1.f, sens = 1.f, spatial = .7f, soft = 1.f, sat = .8f;
    float quality = .5f, fps = 60, corner = 0;
};
static Settings S;

static float iniF(const wchar_t* k, float def) {
    wchar_t b[64]; GetPrivateProfileStringW(L"aura", k, L"", b, 64, g_ini.c_str());
    return b[0] ? (float)_wtof(b) : def;
}
static void iniW(const wchar_t* k, float v) {
    wchar_t b[64]; swprintf(b, 64, L"%g", v);
    WritePrivateProfileStringW(L"aura", k, b, g_ini.c_str());
}
#define SETTINGS_FIELDS(X) \
    X(enabled) X(effect) X(palette) X(autoDJ) X(djPool) X(palChange) X(idle) X(hideFS) X(safe) X(allMon) X(sides) \
    X(bright) X(thick) X(speed) X(sens) X(spatial) X(soft) X(sat) X(quality) X(fps) X(corner)
static void LoadSettings() {
    Settings d;
#define LOADF(f) S.f = (decltype(S.f))iniF(L## #f, (float)d.f);
    SETTINGS_FIELDS(LOADF)
#undef LOADF
    S.effect = std::max(0, std::min(NFX - 1, S.effect));
    if (S.palette >= NPAL || S.palette < -2) S.palette = -1;
    S.bright = clampf(S.bright, .05f, 2.f); S.thick = clampf(S.thick, .01f, .25f);
    S.fps = clampf(S.fps, 15, 144); S.quality = clampf(S.quality, .2f, 1.f);
}
static void SaveSettings() {
#define SAVEF(f) iniW(L## #f, (float)S.f);
    SETTINGS_FIELDS(SAVEF)
#undef SAVEF
}

// =====================================================================================
// GPU: shader
// =====================================================================================
static const char* kHLSL = R"HLSL(
cbuffer CB : register(b0) {
    float4 g0;     // res.x, res.y, time, flow
    float4 g1;     // T (glow size px), softness, brightness, corner radius px
    float4 fx;     // effectA, effectB, mixAB, safe
    float4 b0;     // bass, lowmid, mid, high
    float4 b1;     // air, level, pulse, beatAge
    float4 e0;     // edge energy L T R B
    float4 sp;     // spatial amount, saturation, drop, pan
    float4 sides;  // side mask L T R B
    float4 pal[4];
    float4 spec[16];
    float4 beats[4]; // 8 beats: (age, origin t) pairs
    float4 misc;     // bpm, beat counter
};
struct VSO { float4 pos : SV_Position; };
VSO VS(uint id : SV_VertexID) {
    VSO o; float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); return o;
}
#define BASS b0.x
#define LMID b0.y
#define MID  b0.z
#define HIGH b0.w
#define AIR  b1.x
#define LVL  b1.y
#define PULSE b1.z
#define BAGE b1.w
#define TIME g0.z
#define FLOW g0.w

float sq(float x) { return x * x; }
float hash1(float n) { return frac(sin(n * 127.1) * 43758.5453); }
float hash2(float2 p) { return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453); }
float vnoise(float2 p) {
    float2 i = floor(p), f = frac(p); f = f * f * (3 - 2 * f);
    float a = hash2(i), b = hash2(i + float2(1, 0)), c = hash2(i + float2(0, 1)), d = hash2(i + float2(1, 1));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}
float fbm(float2 p) { float s = 0, a = 0.5; [unroll] for (int i = 0; i < 3; i++) { s += a * vnoise(p); p = p * 2.03 + 17.1; a *= 0.5; } return s / 0.875; }
float3 palAt(float x) { x = frac(x) * 4.0; int i = (int)floor(x); float f = smoothstep(0, 1, frac(x)); return lerp(pal[i & 3].rgb, pal[(i + 1) & 3].rgb, f); }
float3 hsv(float h, float s, float v) { float3 k = saturate(abs(frac(h + float3(0, 2.0 / 3, 1.0 / 3)) * 6 - 3) - 1); return v * lerp(float3(1, 1, 1), k, s); }
float sv(int i) { float4 v = spec[i >> 2]; int c = i & 3; return c == 0 ? v.x : (c == 1 ? v.y : (c == 2 ? v.z : v.w)); }
float specAt(float x) { float fi = saturate(x) * 63.0; int i = (int)fi; int j = min(i + 1, 63); return lerp(sv(i), sv(j), frac(fi)); }
float wrapd(float a) { return frac(a + 0.5) - 0.5; }

// Seamless position around the screen: straight runs along the edges, and arcs (by angle)
// through each corner square, so patterns flow round corners without a diagonal seam.
void perim(float2 px, float2 R, float k, out float t, out float u, out int side, out float P) {
    float2 lo = float2(k, k), hi = R - float2(k, k);
    float w = max(hi.x - lo.x, 1), h = max(hi.y - lo.y, 1);
    float A = 1.5707963 * k; P = 2.0 * (w + h) + 4.0 * A;
    float pos;
    if (px.x > hi.x && px.y < lo.y)      { float2 v = px - float2(hi.x, lo.y); pos = w + atan2(v.x, -v.y) / 1.5707963 * A; }
    else if (px.x > hi.x && px.y > hi.y) { float2 v = px - hi;                 pos = w + A + h + atan2(v.y, v.x) / 1.5707963 * A; }
    else if (px.x < lo.x && px.y > hi.y) { float2 v = px - float2(lo.x, hi.y); pos = 2.0 * w + 2.0 * A + h + atan2(-v.x, v.y) / 1.5707963 * A; }
    else if (px.x < lo.x && px.y < lo.y) { float2 v = px - lo;                 pos = 2.0 * w + 3.0 * A + 2.0 * h + atan2(-v.y, -v.x) / 1.5707963 * A; }
    else {
        float2 c = clamp(px, lo, hi);
        float dl = c.x - lo.x, dr = hi.x - c.x, dt = c.y - lo.y, db = hi.y - c.y;
        float m = min(min(dl, dr), min(dt, db));
        if (m == dt)      pos = dl;                              // top, left -> right
        else if (m == dr) pos = w + A + dt;                      // right, top -> bottom
        else if (m == db) pos = w + 2.0 * A + h + dr;            // bottom, right -> left
        else              pos = 2.0 * w + 3.0 * A + h + db;      // left, bottom -> top
    }
    t = frac(pos / P);
    // side + position along that side (for the spectrum bars): nearest screen edge
    float dl2 = px.x, dt2 = px.y, dr2 = R.x - px.x, db2 = R.y - px.y;
    float m2 = min(min(dl2, dr2), min(dt2, db2));
    if (m2 == dt2)      { side = 1; u = px.x / R.x; }
    else if (m2 == dr2) { side = 2; u = px.y / R.y; }
    else if (m2 == db2) { side = 3; u = 1 - px.x / R.x; }
    else                { side = 0; u = 1 - px.y / R.y; }
}

float4 shock(float age, float org, float t, float dn) {
    if (age > 2.5) return 0;
    float dt = abs(wrapd(t - org)); float front = age * 0.30; float w = 0.010 + 0.025 * age;
    float ring = exp(-sq((dt - front) / w)) * exp(-age * 1.3);
    float core = exp(-sq(dt / 0.03)) * exp(-age * 6.0);
    float r = (ring + core) * exp(-dn / (0.5 + 0.9 * exp(-age * 1.5)));
    return float4(palAt(org * 1.7 + age * 0.25) * r, r);
}
// one lightning strike: a jagged main channel, a thinner fork, a flash that lights the clouds
// and a slow violet afterglow
float4 bolt(float age, float org, float t, float dn, float T, float cloud, float big) {
    if (age > 2.2) return 0;
    float dt = wrapd(t - org); float ad = abs(dt);
    float safe = fx.w;
    float flash = exp(-age * 6.0) * exp(-dn / 1.6) * exp(-sq(dt / 0.16)) * (0.35 + 0.9 * cloud) * (1.0 - 0.55 * safe) * big;
    float after = exp(-age * 1.4) * exp(-dn / 0.9) * exp(-sq(dt / 0.09)) * 0.22 * big;
    float s = flash, a2 = after;
    if (age < 0.9) {
        float flick = safe > 0.5 ? 1.0 : (0.6 + 0.4 * step(0.45, frac(age * 15.0 + org * 7.0)));
        float life = exp(-age * 3.2) * flick;
        float span = 0.055 + 0.03 * big;
        float fall = saturate(1.0 - ad / span);
        if (fall > 0) {   // main channel reaches 2-3 glow widths into the screen
            float path = (0.15 + 2.2 * fbm(float2(dt * 150.0, org * 91.0))) * fall;
            float dd = abs(dn - path);
            s += (exp(-dd * T / 1.1) + exp(-dd * 4.0) * 0.4) * fall * life * 1.15;
        }
        float fo = org + 0.018 * (frac(org * 13.0) > 0.5 ? 1 : -1);
        float dt2 = wrapd(t - fo); float fall2 = saturate(1.0 - abs(dt2) / (span * 0.7));
        if (fall2 > 0) {  // fork
            float path2 = (0.1 + 1.4 * fbm(float2(dt2 * 190.0 + 4.0, org * 57.0))) * fall2;
            float dd2 = abs(dn - path2);
            s += (exp(-dd2 * T / 0.8) + exp(-dd2 * 5.0) * 0.25) * fall2 * life * 0.6 * big;
        }
    }
    float3 c = lerp(palAt(0.8 + dt * 3.0), float3(1, 1, 1), 0.55) * s + palAt(0.35) * a2;
    return float4(c, s + a2);
}

// returns (colour, intensity)
float4 fxEval(int e, float2 px, float2 R, float d, float t, float u, int side, float4 sw, float P, float T) {
    float3 col = 0; float I = 0;
    float dn = d / T;
    [branch] if (e == 0) {          // Aurora Drift
        float n = fbm(float2(t * 9.0 + FLOW * 0.35, FLOW * 0.25 + dn * 0.6));
        float th = 0.7 + 0.7 * n + 0.6 * BASS;
        I = exp(-dn / th) * (0.35 + 0.8 * LVL + 0.4 * BASS) * (0.55 + 0.7 * n);
        col = palAt(t * 1.5 + n * 0.7 + FLOW * 0.04);
    } else if (e == 1) {            // Lo-fi Breath
        float br = 0.5 + 0.5 * sin(FLOW * 0.9);
        float th = 0.8 + 0.35 * br + 0.5 * BASS;
        I = exp(-pow(dn / th, 1.25)) * (0.3 + 0.3 * br + 0.55 * LVL);
        col = palAt(t * 0.8 + FLOW * 0.02 + dn * 0.15);
    } else if (e == 2) {            // Neon Pulse
        float core = exp(-d / (T * 0.05 + 1.0));
        float halo = exp(-dn / (0.55 + 0.9 * PULSE + 0.3 * BASS));
        I = (core * 1.3 + halo * 0.75) * (0.45 + 0.8 * LVL + 1.1 * PULSE);
        col = lerp(palAt(t * 2.0 + FLOW * 0.08), float3(1, 1, 1), core * 0.35);
    } else if (e == 3) {            // Bass Shockwave
        I = exp(-dn / 0.8) * (0.12 + 0.3 * LVL);
        col = palAt(t + FLOW * 0.03);
        float4 acc = 0;
        [unroll] for (int k = 0; k < 4; k++) { acc += shock(beats[k].x, beats[k].y, t, dn); acc += shock(beats[k].z, beats[k].w, t, dn); }
        acc *= 1.6;
        col = (col * I + acc.rgb) / max(I + acc.a, 1e-4); I += acc.a;
    } else if (e == 4) {            // Spark Rush
        I = exp(-dn / 0.7) * (0.12 + 0.25 * LVL); col = palAt(t + FLOW * 0.05);
        float3 acc = 0; float ai = 0;
        [unroll] for (int L = 0; L < 2; L++) {
            float Nn = 90.0 + L * 50.0; float dir = L == 0 ? 1.0 : -1.0;
            float uu = t * Nn - dir * FLOW * (3.0 + L * 2.0);
            float cell = floor(uu); float f = frac(uu);
            float h = hash1(cell + L * 91.7);
            float dens = 0.25 + 0.6 * saturate(HIGH * 0.8 + AIR * 0.6 + PULSE * 0.3);
            if (h < dens) {
                float depth = hash1(cell * 1.7 + 3.1 + L) * T * 0.9;
                float cellPx = P / Nn;
                float2 q = float2((f - 0.5) * cellPx, d - depth);
                float rad = 1.5 + 3.0 * hash1(cell + 7.7) + 2.5 * (HIGH + PULSE);
                float tw = 0.55 + 0.45 * sin(TIME * (6 + 14 * h) + h * 40);
                float s = exp(-dot(q, q) / (rad * rad)) * tw * (0.8 + 1.2 * AIR + PULSE);
                acc += lerp(palAt(h * 2.0 + L * 0.3), float3(1, 1, 1), 0.35) * s; ai += s;
            }
        }
        col = (col * I + acc) / max(I + ai, 1e-4); I += ai;
    } else if (e == 5) {            // Comet Chase
        float3 acc = 0; float ai = 0;
        [unroll] for (int k = 0; k < 3; k++) {
            float head = frac(FLOW * 0.055 * (1.0 + 0.15 * k) + k / 3.0);
            float dt = frac(head - t);
            float tail = exp(-dt * 14.0) * (dt < 0.6 ? 1.0 : 0.0);
            float hg = exp(-sq(wrapd(head - t) * P / (T * 0.6)));
            float r = (tail * 0.9 + hg * 1.2) * exp(-dn / (0.35 + 0.9 * tail + 0.5 * BASS));
            acc += palAt(k / 3.0 + dt * 1.5) * r; ai += r;
        }
        I = ai * (0.6 + 0.8 * LVL + 0.6 * PULSE) + exp(-dn / 0.6) * 0.08;
        col = ai > 1e-4 ? acc / ai : palAt(t);
    } else if (e == 6) {            // Velvet Night: deep, slow breathing velvet
        float n = fbm(float2(t * 6.0 + FLOW * 0.12, dn * 0.5 + FLOW * 0.08));
        float br = 0.5 + 0.5 * sin(FLOW * 0.5);
        I = exp(-dn / (0.75 + 0.35 * br + 0.45 * BASS)) * (0.3 + 0.25 * br + 0.55 * LVL) * (0.65 + 0.7 * n);
        col = palAt(n * 0.6 + t * 0.5 + FLOW * 0.01);
    } else if (e == 7) {            // Ember Hearth
        float n = fbm(float2(t * 40.0, dn * 1.6 - FLOW * 1.3));
        float n2 = vnoise(float2(t * 120.0, dn * 4.0 - FLOW * 3.0));
        float hgt = 0.9 + 0.9 * BASS + 0.5 * LVL;
        float fl = saturate(n * 1.5 + n2 * 0.25 - dn / hgt);
        I = pow(fl, 1.4) * 1.5 * (0.55 + 0.6 * LVL) + exp(-dn / 0.5) * 0.15;
        col = palAt(fl * 0.74);
    } else if (e == 8) {            // Ocean Tide
        float x = t * P / T;
        float wv = 0.55 + 0.25 * sin(x * 0.35 + FLOW * 1.4) + 0.18 * sin(x * 0.83 - FLOW * 2.1) + 0.12 * sin(x * 1.7 + FLOW * 0.9) + 0.7 * BASS;
        float body = 1 - smoothstep(wv - 0.15, wv + 0.1, dn);
        float foam = exp(-sq((dn - wv) / 0.06)) * (0.4 + 1.2 * HIGH);
        I = body * 0.45 * (0.7 + 0.5 * LVL) + foam * 0.8 + exp(-dn / 1.5) * 0.12;
        col = lerp(palAt(dn * 0.35 + t * 0.3 + FLOW * 0.02), float3(1, 1, 1), foam * 0.5);
    } else if (e == 9) {            // Heartbeat: lub-dub on every kick, a pressure ring rolls inward
        float a = BAGE;
        float lub = exp(-sq(a / 0.07)), dub = 0.7 * exp(-sq((a - 0.26) / 0.085));
        float k = saturate(LVL * 2 + 0.3) * (0.7 + 0.5 * PULSE);
        float hb = (lub + dub) * k;
        float rest = 0.26 + 0.08 * sin(TIME * 1.2);
        float ring = exp(-sq((dn - (0.25 + a * 2.6)) / 0.3)) * exp(-a * 2.8) * k;
        float core = exp(-sq((px.x / R.x - 0.5) / 0.32)) * sw.w + exp(-sq((px.y / R.y - 0.5) / 0.32)) * (sw.x + sw.z);
        I = exp(-dn / (0.45 + 1.0 * hb)) * (rest + 1.35 * hb) * (0.8 + 0.45 * core) + ring * 0.45;
        col = palAt(0.05 + hb * 0.18 + t * 0.15 + ring * 0.15);
    } else if (e == 10) {           // Liquid Plasma
        float x = t * 24.0, y = dn * 2.2;
        float v = sin(x + FLOW * 1.1) + sin(y * 1.3 - FLOW * 1.7) + sin((x * 0.6 + y) * 1.4 + FLOW * 0.8)
                + sin(length(float2(x * 0.3, y) - float2(sin(FLOW * 0.5) * 3, 0)) * 1.8);
        I = exp(-dn / (0.75 + 0.6 * LVL + 0.4 * BASS)) * (0.45 + 0.8 * LVL + 0.5 * PULSE) * (0.75 + 0.25 * sin(v * 2.0));
        col = palAt(v * 0.18 + FLOW * 0.05);
    } else if (e == 11) {           // Starlight
        I = exp(-dn / 0.9) * (0.1 + 0.25 * LVL); col = palAt(t * 0.6 + FLOW * 0.01);
        float cs = T * 0.35 + 6.0;
        float2 q = float2(t * P, d) / cs; float2 ci = floor(q); float2 cf = frac(q) - 0.5;
        float h = hash2(ci + 17.0);
        if (h > 0.45) {
            float2 o = (float2(hash2(ci + 3.1), hash2(ci + 9.2)) - 0.5) * 0.6;
            float r2 = dot(cf - o, cf - o);
            float tw = pow(0.5 + 0.5 * sin(TIME * (1.5 + 3 * h) + h * 60), 3.0);
            float b = (tw * (0.5 + 1.2 * HIGH + 0.8 * AIR) + PULSE * 0.8 * step(0.8, h)) * exp(-ci.y * 0.35);
            float s = exp(-r2 / 0.012) * b + exp(-r2 / 0.15) * b * 0.15;
            col = (col * I + lerp(palAt(h * 3), float3(1, 1, 1), 0.5) * s) / max(I + s, 1e-4); I += s;
        }
    } else if (e == 12) {           // Northern Lights: curtains with fine vertical rays
        float n = fbm(float2(t * 10.0 + FLOW * 0.15, FLOW * 0.1));
        float rays = 0.72 + 0.28 * vnoise(float2(t * P / (T * 0.45), FLOW * 0.5));
        float h = 0.8 + 1.5 * n + 0.6 * BASS;
        float cur = smoothstep(0.25, 0.75, n);
        I = exp(-dn / h) * cur * rays * (0.5 + 0.9 * LVL) * 1.35 + exp(-dn / 0.5) * 0.08;
        col = palAt(n * 0.8 + dn / h * 0.35 + FLOW * 0.02);
    } else if (e == 13) {           // Golden Hour: low sun, warmest and deepest along the bottom
        float n = fbm(float2(t * 5.0 - FLOW * 0.06, dn * 0.4 + FLOW * 0.05));
        float sun = 0.6 + 0.6 * sw.w - 0.15 * sw.y;
        I = exp(-dn / (0.8 + 0.5 * n + 0.45 * BASS + 0.4 * sw.w)) * (0.32 + 0.6 * LVL) * sun * (0.75 + 0.5 * n);
        col = palAt(0.1 + n * 0.5 + sw.w * 0.3 + dn * 0.1);
    } else if (e == 14) {           // Thunder: rolling storm clouds, forked strikes on the beat
        float n = fbm(float2(t * 14.0 - FLOW * 0.2, FLOW * 0.15));
        float n2 = fbm(float2(t * 31.0 + 3.0, dn * 0.8 - FLOW * 0.3));
        float cloud = saturate(n * n2 * 2.2);
        I = exp(-dn / (0.6 + 0.6 * n)) * (0.12 + 0.28 * LVL + 0.22 * BASS) * (0.4 + cloud);
        col = palAt(0.5 + n * 0.3);
        float4 acc = bolt(beats[0].x, beats[0].y, t, dn, T, cloud, 1.0) + bolt(beats[0].z, beats[0].w, t, dn, T, cloud, 0.75)
                   + bolt(beats[1].x, beats[1].y, t, dn, T, cloud, 0.55);
        col = (col * I + acc.rgb) / max(I + acc.a, 1e-4); I += acc.a;
    } else if (e == 15) {           // Zen Focus
        float br = 0.5 + 0.5 * sin(FLOW * 0.35 + t * 6.2832);
        I = exp(-dn / 0.9) * (0.16 + 0.12 * br + 0.2 * LVL);
        col = palAt(t * 0.5 + FLOW * 0.008);
    } else if (e == 16) {           // Surround Stage
        float ev = dot(sw, e0) * (0.3 + LVL);
        I = exp(-dn / (0.35 + 1.1 * ev)) * (0.08 + 1.4 * ev) * (0.8 + 0.4 * PULSE);
        col = palAt(dot(sw, float4(0, 0.25, 0.5, 0.75)) + MID * 0.15 + FLOW * 0.01);
    } else if (e == 17) {           // Corner Bloom
        float2 c = float2(px.x < R.x * 0.5 ? 0 : R.x, px.y < R.y * 0.5 ? 0 : R.y);
        float2 v = px - c; float r = length(v) / T; float ang = atan2(abs(v.y), abs(v.x));
        float petals = 0.5 + 0.5 * cos(ang * 8.0 + FLOW * 1.2 - r * 0.8);
        float bloomR = 1.2 + 2.5 * BASS + 1.5 * PULSE;
        I = exp(-r / bloomR) * (0.4 + 0.6 * petals) * (0.4 + 0.9 * LVL) + exp(-dn / 0.6) * 0.15;
        col = palAt(r * 0.15 - FLOW * 0.06 + petals * 0.2);
    } else if (e == 18) {           // Fireflies: soft lights that drift, bob and blink
        I = exp(-dn / 0.8) * (0.07 + 0.16 * LVL); col = palAt(t * 0.7 + FLOW * 0.01);
        float3 acc = 0; float ai = 0;
        [unroll] for (int L = 0; L < 2; L++) {
            float cs0 = T * (0.9 + 0.5 * L) + 8.0;
            float Nn = max(round(P / cs0), 4.0); float cs = P / Nn;      // whole cells: no seam at the wrap
            float x = t * Nn + FLOW * (0.06 + 0.05 * L) * (L == 0 ? 1 : -1);
            float fx0 = floor(x);
            float2 ci = float2(fx0 - Nn * floor(fx0 / Nn), floor(d / cs));   // positive modulo
            float2 cf = float2(frac(x), frac(d / cs)) - 0.5;
            float h = hash2(ci + 31.0 * L);
            if (h > 0.5 && ci.y < 3.0) {
                float2 o = (float2(hash2(ci + 3.1), hash2(ci + 9.2)) - 0.5) * 0.5
                         + float2(sin(TIME * 0.6 + h * 40.0), cos(TIME * 0.45 + h * 23.0)) * 0.18;
                float r2 = dot(cf - o, cf - o);
                float blink = smoothstep(0.2, 1.0, sin(TIME * (0.5 + 0.9 * h) + h * 50.0));
                float b = blink * (0.55 + 0.8 * HIGH + 0.5 * PULSE) * exp(-ci.y * 0.6);
                float s = exp(-r2 / 0.012) * b + exp(-r2 / 0.09) * b * 0.3;
                acc += lerp(palAt(h * 2.0), float3(1, 1, 0.85), 0.35) * s; ai += s;
            }
        }
        col = (col * I + acc) / max(I + ai, 1e-4); I += ai;
    } else if (e == 19) {           // Rainy Window: drops sliding down the side glass
        float n = fbm(float2(t * 9.0, dn * 0.6 - FLOW * 0.2));
        I = exp(-dn / (0.75 + 0.4 * n)) * (0.24 + 0.42 * LVL) * (0.7 + 0.6 * n);
        col = palAt(n * 0.6 + t * 0.4);
        float cw = T * 0.42; float c = floor(d / cw);
        float h = hash1(c * 7.3 + (px.x < R.x * 0.5 ? 0 : 31.0));
        float sideW = sw.x + sw.z;
        if (c < 4.0 && sideW > 0.05) {
            float head = frac(FLOW * (0.03 + 0.05 * h) + h * 5.0) * 1.25 - 0.1;
            float behind = head - px.y / R.y;
            float trail = behind > 0 ? exp(-behind * 7.0) : 0.0;
            float hd = exp(-sq(behind * R.y / (T * 0.22)));
            float lane = exp(-sq((d - (c + 0.5) * cw) / (cw * 0.14)));
            float s = lane * (trail * 0.45 + hd * 1.3) * (0.45 + 0.8 * HIGH + 0.4 * PULSE) * sideW * step(0.3, h);
            col = (col * I + lerp(palAt(h * 2.0 + 0.5), float3(1, 1, 1), 0.45) * s) / max(I + s, 1e-4); I += s;
        }
    } else if (e == 20) {           // Liquid Silk: soft satin bands gliding round the screen
        float b = exp(-sq(wrapd(t - FLOW * 0.03) / 0.08)) + 0.75 * exp(-sq(wrapd(t - FLOW * 0.021 - 0.37) / 0.11))
                + 0.55 * exp(-sq(wrapd(t + FLOW * 0.017 - 0.7) / 0.07));
        b = saturate(b);
        float sheen = 0.5 + 0.5 * sin(t * 40.0 - FLOW * 1.5 + dn * 2.0);
        I = exp(-dn / (0.55 + 0.7 * b + 0.3 * BASS)) * (0.34 + 0.85 * b) * (0.5 + 0.7 * LVL) * (0.85 + 0.15 * sheen);
        col = palAt(b * 0.5 + t * 0.6 + sheen * 0.1);
    } else if (e == 21) {           // Candlelight: warm room light with a natural flicker
        float fl = 0.55 * vnoise(float2(TIME * 1.3, 1.0)) + 0.3 * vnoise(float2(TIME * 4.1, 7.0)) + 0.15 * vnoise(float2(TIME * 9.0, 13.0));
        fl = lerp(fl, 0.6, fx.w * 0.6);
        float n = fbm(float2(t * 12.0, dn * 0.8 - FLOW * 0.4));
        I = exp(-dn / (0.7 + 0.45 * fl + 0.35 * BASS)) * (0.35 + 0.45 * fl + 0.4 * LVL) * (0.8 + 0.4 * n) * (0.8 + 0.35 * sw.w);
        col = palAt(0.15 + fl * 0.3 + n * 0.25 + dn * 0.12);
    } else if (e == 22) {           // Euphoria: colour swells + soft bursts that spread on each beat
        float n = fbm(float2(t * 7.0 + FLOW * 0.25, FLOW * 0.2));
        I = exp(-dn / (0.65 + 0.6 * LVL + 0.4 * BASS)) * (0.42 + 0.75 * LVL) * (0.7 + 0.5 * n);
        col = palAt(t * 2.0 + FLOW * 0.06 + n * 0.4);
        float3 acc = 0; float ai = 0;
        [unroll] for (int k = 0; k < 3; k++) {
            float2 bb[2] = { beats[k].xy, beats[k].zw };
            [unroll] for (int j = 0; j < 2; j++) {
                float a = bb[j].x;
                if (a < 1.4) {
                    float dtb = abs(wrapd(t - bb[j].y)); float spread = 0.03 + a * 0.16;
                    float s = exp(-sq(dtb / spread)) * exp(-a * 2.6) * exp(-dn / (0.6 + 0.9 * exp(-a * 2.0))) * 0.95;
                    acc += palAt(bb[j].y * 3.0 + 0.5) * s; ai += s;
                }
            }
        }
        float dr = sp.z * exp(-dn / 1.0) * 0.5;       // a drop lights the whole edge (never the screen)
        acc += palAt(t + 0.25) * dr; ai += dr;
        col = (col * I + acc) / max(I + ai, 1e-4); I += ai;
    } else {                        // Deep Space: drifting nebula with rare stars
        float n = fbm(float2(t * 8.0 + FLOW * 0.05, dn * 0.7 - FLOW * 0.03));
        float n2 = fbm(float2(t * 17.0 - FLOW * 0.04, dn * 1.3 + 5.0));
        I = exp(-dn / (0.9 + 0.6 * n)) * (0.2 + 0.38 * LVL + 0.15 * BASS) * (0.35 + 1.5 * n * n2);
        col = palAt(n2 * 0.9 + n * 0.3);
        float cs = T * 0.5 + 6.0;
        float2 q = float2(t * P, d) / cs; float2 ci = floor(q); float2 cf = frac(q) - 0.5;
        float h = hash2(ci + 5.0);
        if (h > 0.78) {
            float r2 = dot(cf, cf);
            float tw = pow(0.5 + 0.5 * sin(TIME * (0.8 + 2.0 * h) + h * 70.0), 4.0);
            float s = (exp(-r2 / 0.008) + exp(-r2 / 0.1) * 0.12) * tw * (0.6 + 1.0 * HIGH) * exp(-ci.y * 0.4);
            col = (col * I + float3(0.95, 0.95, 1.0) * s) / max(I + s, 1e-4); I += s;
        }
    }
    return float4(col, I);
}

float4 PS(VSO i) : SV_Target {
    float2 R = g0.xy; float2 px = i.pos.xy;
    float T = g1.x; float rad = g1.w;
    float2 q = abs(px - R * 0.5) - R * 0.5 + rad;
    float sd = length(max(q, 0)) + min(max(q.x, q.y), 0) - rad;
    float d = max(-sd, 0);
    if (d > T * 5.5) return float4(0, 0, 0, 0);
    float dl = px.x, dt = px.y, dr = R.x - px.x, db = R.y - px.y;
    float dm = min(min(dl, dr), min(dt, db));
    float4 sw = exp(-(float4(dl, dt, dr, db) - dm) / (T * 0.6));
    sw /= dot(sw, float4(1, 1, 1, 1));
    float t, u, P; int side;
    perim(px, R, min(T * 5.5, 0.45 * min(R.x, R.y)), t, u, side, P);
    float4 A = fxEval((int)fx.x, px, R, d, t, u, side, sw, P, T);
    // patterns are not periodic round the screen: blend the end of the loop into its start, so there is no seam
    float wseam = smoothstep(0.9, 1.0, t);
    [branch] if (wseam > 0.0) {
        float4 A2 = fxEval((int)fx.x, px, R, d, t - 1.0, u, side, sw, P, T);
        float Ia = lerp(A.a, A2.a, wseam);
        A = float4(lerp(A.rgb * A.a, A2.rgb * A2.a, wseam) / max(Ia, 1e-4), Ia);
    }
    float3 col = A.rgb; float I = A.a;
    [branch] if (fx.z > 0.001) {
        float4 B = fxEval((int)fx.y, px, R, d, t, u, side, sw, P, T);
        float3 c = lerp(A.rgb * A.a, B.rgb * B.a, fx.z);
        I = lerp(A.a, B.a, fx.z); col = c / max(I, 1e-4);
    }
    float ev = dot(sw, e0);
    I *= lerp(1.0, 0.25 + 1.1 * ev, sp.x);
    I *= dot(sw, sides);
    I = pow(max(I, 0), 1.0 / g1.y) * g1.z;
    // keep the middle of the screen clean: glow fades out well before the cut-off
    float dn = d / T;
    I *= exp(-sq(dn / (2.6 * g1.y))) * (1 - smoothstep(3.8, 5.5, dn));
    float l = dot(col, float3(0.299, 0.587, 0.114)); col = lerp(float3(l, l, l), col, sp.y);
    float a = saturate(I);
    return float4(saturate(col * I), a);
}
)HLSL";

struct CB {
    float g0[4], g1[4], fx[4], b0[4], b1[4], e0[4], sp[4], sides[4];
    float pal[4][4]; float spec[64]; float beats[16]; float misc[4];
};
static_assert(sizeof(CB) % 16 == 0, "cbuffer alignment");

// =====================================================================================
// GPU: device + overlays (one click-through window per monitor)
// =====================================================================================
static ID3D11Device* g_dev = nullptr; static ID3D11DeviceContext* g_ctx = nullptr;
static IDXGIFactory2* g_fac = nullptr; static IDCompositionDevice* g_dcomp = nullptr;
static ID3D11VertexShader* g_vs = nullptr; static ID3D11PixelShader* g_ps = nullptr; static ID3D11Buffer* g_cb = nullptr;
static HINSTANCE g_inst; static HWND g_main = nullptr;

struct Overlay {
    HWND hwnd = nullptr; HMONITOR mon = nullptr; RECT rc{}; int w = 0, h = 0, sw = 0, sh = 0;
    IDXGISwapChain1* sc = nullptr; ID3D11RenderTargetView* rtv = nullptr;
    IDCompositionTarget* tgt = nullptr; IDCompositionVisual* vis = nullptr;
    float fsFade = 1.f; bool shown = false; bool blank = false;
};
static std::vector<Overlay> g_ov;

typedef HRESULT(WINAPI* PFN_D3DCompile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
typedef HRESULT(WINAPI* PFN_DCompCreate)(IDXGIDevice*, REFIID, void**);

static uint32_t Fnv(const char* s) { uint32_t h = 2166136261u; while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; } return h; }

static bool LoadShaders() {
    std::wstring cache = g_dir + L"\\shader.cache";
    uint32_t hash = Fnv(kHLSL) ^ 0x5u;
    std::vector<char> vsb, psb;
    if (FILE* f = _wfopen(cache.c_str(), L"rb")) { // compiled shader cache: fast start
        uint32_t hh = 0, a = 0, b = 0;
        if (fread(&hh, 4, 1, f) == 1 && hh == hash && fread(&a, 4, 1, f) == 1 && a < (1u << 20)) {
            vsb.resize(a);
            if (fread(vsb.data(), 1, a, f) == a && fread(&b, 4, 1, f) == 1 && b < (1u << 22)) {
                psb.resize(b); if (fread(psb.data(), 1, b, f) != b) psb.clear();
            }
        }
        fclose(f);
    }
    if (vsb.empty() || psb.empty()) {
        HMODULE dc = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!dc) { Log("d3dcompiler_47.dll missing"); return false; }
        auto comp = (PFN_D3DCompile)(void*)GetProcAddress(dc, "D3DCompile");
        if (!comp) return false;
        auto build = [&](const char* entry, const char* target, std::vector<char>& out) {
            ID3DBlob* code = nullptr; ID3DBlob* err = nullptr;
            HRESULT hr = comp(kHLSL, strlen(kHLSL), "aura.hlsl", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
            if (err) { Log("shader %s: %s", entry, (const char*)err->GetBufferPointer()); err->Release(); }
            if (FAILED(hr) || !code) return false;
            out.assign((const char*)code->GetBufferPointer(), (const char*)code->GetBufferPointer() + code->GetBufferSize());
            code->Release(); return true;
        };
        if (!build("VS", "vs_4_0", vsb) || !build("PS", "ps_4_0", psb)) return false;
        if (FILE* f = _wfopen(cache.c_str(), L"wb")) {
            uint32_t a = (uint32_t)vsb.size(), b = (uint32_t)psb.size();
            fwrite(&hash, 4, 1, f); fwrite(&a, 4, 1, f); fwrite(vsb.data(), 1, a, f); fwrite(&b, 4, 1, f); fwrite(psb.data(), 1, b, f);
            fclose(f);
        }
    }
    if (FAILED(g_dev->CreateVertexShader(vsb.data(), vsb.size(), nullptr, &g_vs))) return false;
    if (FAILED(g_dev->CreatePixelShader(psb.data(), psb.size(), nullptr, &g_ps))) return false;
    return true;
}

static void DestroyOverlays() {
    for (auto& o : g_ov) {
        if (o.tgt) o.tgt->SetRoot(nullptr);
        SafeRelease(o.vis); SafeRelease(o.tgt); SafeRelease(o.rtv); SafeRelease(o.sc);
        if (o.hwnd) DestroyWindow(o.hwnd);
    }
    g_ov.clear();
    if (g_dcomp) g_dcomp->Commit();
}

static void DestroyDevice() {
    DestroyOverlays();
    SafeRelease(g_cb); SafeRelease(g_ps); SafeRelease(g_vs); SafeRelease(g_dcomp); SafeRelease(g_fac);
    if (g_ctx) g_ctx->ClearState();
    SafeRelease(g_ctx); SafeRelease(g_dev);
}

static bool InitDevice() {
    D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, fl, 3, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx);
    if (FAILED(hr)) hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, fl, 3, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx);
    if (FAILED(hr)) { Log("D3D11CreateDevice failed 0x%08X", (unsigned)hr); return false; }
    IDXGIDevice* dx = nullptr; IDXGIAdapter* ad = nullptr;
    g_dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dx);
    if (!dx) return false;
    dx->GetAdapter(&ad);
    if (ad) { ad->GetParent(__uuidof(IDXGIFactory2), (void**)&g_fac); ad->Release(); }
    HMODULE dcm = LoadLibraryW(L"dcomp.dll");
    auto create = dcm ? (PFN_DCompCreate)(void*)GetProcAddress(dcm, "DCompositionCreateDevice") : nullptr;
    if (create) create(dx, __uuidof(IDCompositionDevice), (void**)&g_dcomp);
    dx->Release();
    if (!g_fac || !g_dcomp) { Log("DXGI factory / DirectComposition unavailable"); return false; }
    if (!LoadShaders()) return false;
    D3D11_BUFFER_DESC bd = { sizeof(CB), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
    if (FAILED(g_dev->CreateBuffer(&bd, nullptr, &g_cb))) return false;
    return true;
}

static LRESULT CALLBACK OverlayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(h, m, w, l);
}

static BOOL CALLBACK MonEnum(HMONITOR m, HDC, LPRECT, LPARAM lp) { ((std::vector<HMONITOR>*)lp)->push_back(m); return TRUE; }

static bool CreateOverlays() {
    std::vector<HMONITOR> mons;
    EnumDisplayMonitors(nullptr, nullptr, MonEnum, (LPARAM)&mons);
    for (HMONITOR m : mons) {
        MONITORINFO mi{ sizeof(mi) }; GetMonitorInfoW(m, &mi);
        if (!S.allMon && !(mi.dwFlags & MONITORINFOF_PRIMARY)) continue;
        Overlay o; o.mon = m; o.rc = mi.rcMonitor;
        o.w = o.rc.right - o.rc.left; o.h = o.rc.bottom - o.rc.top;
        o.sw = std::max(64, (int)(o.w * S.quality)); o.sh = std::max(64, (int)(o.h * S.quality));
        o.hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
                                 L"AuraEdgeOverlay", L"Aura Edge", WS_POPUP, o.rc.left, o.rc.top, o.w, o.h, nullptr, nullptr, g_inst, nullptr);
        if (!o.hwnd) continue;
        SetLayeredWindowAttributes(o.hwnd, 0, 255, LWA_ALPHA);
        DXGI_SWAP_CHAIN_DESC1 d = {};
        d.Width = o.sw; d.Height = o.sh; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.BufferCount = 2; d.Scaling = DXGI_SCALING_STRETCH;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL; d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        HRESULT hr = g_fac->CreateSwapChainForComposition(g_dev, &d, nullptr, &o.sc);
        if (FAILED(hr)) { Log("swapchain failed 0x%08X", (unsigned)hr); DestroyWindow(o.hwnd); continue; }
        ID3D11Texture2D* bb = nullptr;
        o.sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
        if (bb) { g_dev->CreateRenderTargetView(bb, nullptr, &o.rtv); bb->Release(); }
        g_dcomp->CreateTargetForHwnd(o.hwnd, TRUE, &o.tgt);
        g_dcomp->CreateVisual(&o.vis);
        if (!o.tgt || !o.vis || !o.rtv) { SafeRelease(o.vis); SafeRelease(o.tgt); SafeRelease(o.rtv); SafeRelease(o.sc); DestroyWindow(o.hwnd); continue; }
        o.vis->SetContent(o.sc);
        D2D_MATRIX_3X2_F mt; mt._11 = (float)o.w / o.sw; mt._12 = 0; mt._21 = 0; mt._22 = (float)o.h / o.sh; mt._31 = 0; mt._32 = 0;
        o.vis->SetTransform(mt);
        o.vis->SetBitmapInterpolationMode(DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR);
        o.tgt->SetRoot(o.vis);
        g_ov.push_back(o);
    }
    g_dcomp->Commit();
    Log("overlays: %d", (int)g_ov.size());
    return !g_ov.empty();
}

// =====================================================================================
// Live state
// =====================================================================================
static AudioEngine g_audio;
static AudioFrame g_af;
static float g_b[5] = {}, g_lvl = 0, g_spec[64] = {}, g_edge[4] = { 1, 1, 1, 1 }, g_pan = 0;
static double g_time = 0, g_flow = 0, g_last = 0, g_lastSound = -100, g_lastFlash = -10, g_lastSwitch = 0, g_lastPalTime = 0;
static float g_pulse = 0, g_beatAge = 10, g_drop = 0, g_master = 0, g_mix = 0;
static int g_effA = 0, g_effB = 0, g_beatSeen = 0, g_dropSeen = 0, g_songSeen = 0, g_beatsSincePal = 0, g_beatCounter = 0;
struct Beat { float age = 99; int side = 3; float u = .5f; };
static Beat g_beats[8];
static float g_palCur[4][3], g_palTgt[4][3];
static bool g_needRebuild = false, g_deviceLost = false, g_showcase = false;
static NOTIFYICONDATAW g_nid = {};
static UINT g_taskbarMsg = 0;

static void HexToRgb(unsigned c, float o[3]) { o[0] = ((c >> 16) & 255) / 255.f; o[1] = ((c >> 8) & 255) / 255.f; o[2] = (c & 255) / 255.f; }
static void HsvToRgb(float h, float s, float v, float o[3]) {
    h = h - floorf(h);
    for (int k = 0; k < 3; k++) {
        float x = fabsf(fmodf(h * 6.f + (k == 0 ? 0.f : k == 1 ? 4.f : 2.f), 6.f) - 3.f) - 1.f;
        o[k] = v * (1.f - s + s * clampf(x, 0, 1));
    }
}
static void SetPaletteFixed(int idx) { for (int i = 0; i < 4; i++) HexToRgb(kPals[idx].c[i], g_palTgt[i]); }
static void SetPaletteRandomHarmony() {
    float h = frand(); int scheme = irand(4);
    float hs[4];
    switch (scheme) {
    case 0: hs[0] = h; hs[1] = h + .07f; hs[2] = h + .14f; hs[3] = h - .07f; break;    // analogous
    case 1: hs[0] = h; hs[1] = h + .333f; hs[2] = h + .666f; hs[3] = h + .16f; break; // triad
    case 2: hs[0] = h; hs[1] = h + .5f; hs[2] = h + .06f; hs[3] = h + .56f; break;    // complementary
    default: hs[0] = h; hs[1] = h + .42f; hs[2] = h + .58f; hs[3] = h + .1f; break;   // split
    }
    for (int i = 0; i < 4; i++) HsvToRgb(hs[i], .5f + .35f * frand(), .92f + .08f * frand(), g_palTgt[i]);
}
static void ApplyPaletteSetting(bool change) { // change=true: palette rotation event
    if (S.palette >= 0) { SetPaletteFixed(S.palette); return; }
    if (S.palette == -2) { SetPaletteRandomHarmony(); return; }
    if (change) { int p; do { p = irand(NPAL); } while (NPAL > 1 && memcmp(kPals[p].c, kPals[kEffectPal[g_effB]].c, sizeof(unsigned) * 4) == 0 && frand() < .7f); SetPaletteFixed(p); }
    else SetPaletteFixed(kEffectPal[g_effB]);
}

static void UpdateTip() {
    wchar_t tip[128];
    if (!S.enabled) swprintf(tip, 128, L"Aura Edge - off");
    else swprintf(tip, 128, L"Aura Edge - %ls%ls", kEffects[S.effect], S.autoDJ ? L" (Auto DJ)" : L"");
    wcsncpy(g_nid.szTip, tip, 127);
    g_nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

static void SetEffect(int e, bool save = true) {
    e = ((e % NFX) + NFX) % NFX;
    if (g_mix > 0.f) { g_effA = g_effB; }
    g_effB = e; g_mix = (g_effA == g_effB) ? 0.f : 0.0001f;
    S.effect = e; g_lastSwitch = g_time;
    ApplyPaletteSetting(false);
    if (save) SaveSettings();
    UpdateTip();
}

static void RandomEffect() {
    const auto& pool = kPools[std::max(0, std::min(4, S.djPool))];
    int e = S.effect;
    for (int i = 0; i < 8 && e == S.effect; i++) e = pool[irand((int)pool.size())];
    SetEffect(e, false);
}

static void OnBeat(float strength) {
    g_beatCounter++;
    float amp = clampf(strength * (0.6f + 0.4f * S.sens), 0, 1);
    if (S.safe) { if (g_time - g_lastFlash > 0.34) { g_pulse = std::max(g_pulse, amp * .55f); g_lastFlash = g_time; } }
    else g_pulse = std::max(g_pulse, amp);
    g_beatAge = 0;
    for (int i = 7; i > 0; i--) g_beats[i] = g_beats[i - 1];
    Beat b; b.age = 0; b.u = .25f + .5f * frand();
    if (S.spatial > 0 && g_af.channels > 2) { // surround: wave starts on the loudest side
        int best = 0; for (int k = 1; k < 4; k++) if (g_edge[k] > g_edge[best]) best = k;
        b.side = frand() < .75f ? best : irand(4);
    } else if (g_pan < -.25f) b.side = 0;
    else if (g_pan > .25f) b.side = 2;
    else b.side = frand() < .6f ? 3 : irand(4);
    g_beats[0] = b;
    if (S.palChange == 2 && ++g_beatsSincePal >= 16) { g_beatsSincePal = 0; ApplyPaletteSetting(true); }
}

// -------------------------------------------------------------------------------------
static HMONITOR FullscreenMonitor() {
    HWND fg = GetForegroundWindow(); if (!fg) return nullptr;
    wchar_t cls[64] = {}; GetClassNameW(fg, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd")) return nullptr;
    RECT r; if (!GetWindowRect(fg, &r)) return nullptr;
    HMONITOR m = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) }; GetMonitorInfoW(m, &mi);
    if (r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom) return m;
    return nullptr;
}

static void FillCB(CB& c, const Overlay& o, float bright) {
    memset(&c, 0, sizeof(c));
    float T = S.thick * o.sh;
    c.g0[0] = (float)o.sw; c.g0[1] = (float)o.sh; c.g0[2] = (float)g_time; c.g0[3] = (float)g_flow;
    c.g1[0] = T; c.g1[1] = S.soft; c.g1[2] = bright; c.g1[3] = S.corner * S.quality;
    c.fx[0] = (float)g_effA; c.fx[1] = (float)g_effB; c.fx[2] = g_mix; c.fx[3] = S.safe ? 1.f : 0.f;
    if (g_mix <= 0.f) c.fx[0] = (float)g_effB;
    for (int i = 0; i < 4; i++) c.b0[i] = g_b[i];
    c.b1[0] = g_b[4]; c.b1[1] = g_lvl; c.b1[2] = g_pulse; c.b1[3] = g_beatAge;
    for (int i = 0; i < 4; i++) c.e0[i] = g_edge[i];
    c.sp[0] = S.spatial; c.sp[1] = S.sat; c.sp[2] = g_drop; c.sp[3] = g_pan;
    for (int i = 0; i < 4; i++) c.sides[i] = (S.sides >> i) & 1 ? 1.f : 0.f;
    for (int i = 0; i < 4; i++) { for (int k = 0; k < 3; k++) c.pal[i][k] = g_palCur[i][k]; c.pal[i][3] = 1; }
    for (int i = 0; i < 64; i++) c.spec[i] = g_spec[i];
    // beats: perimeter position t on this monitor (same layout as the shader's perim())
    float k = std::min(T * 5.5f, 0.45f * std::min((float)o.sw, (float)o.sh));
    float w = std::max(1.f, o.sw - 2 * k), h = std::max(1.f, o.sh - 2 * k), A = 1.5707963f * k, P = 2 * (w + h) + 4 * A;
    for (int i = 0; i < 8; i++) {
        const Beat& b = g_beats[i]; float pos;
        switch (b.side) {
        case 1: pos = b.u * w; break;
        case 2: pos = w + A + b.u * h; break;
        case 3: pos = w + 2 * A + h + b.u * w; break;
        default: pos = 2 * w + 3 * A + h + b.u * h;
        }
        c.beats[i * 2] = b.age; c.beats[i * 2 + 1] = pos / P;
    }
    c.misc[0] = g_af.bpm; c.misc[1] = (float)g_beatCounter;
}

static void SmoothTo(float& x, float target, float dt, float up, float down) {
    float r = target > x ? up : down; x += (target - x) * (1.f - expf(-dt * r));
}

static void Update(double now) {
    float dt = (float)std::min(0.1, now - g_last); g_last = now;
    g_time += dt; if (g_time > 3600) g_time -= 3600;
    g_af = g_audio.get();
    const AudioFrame& a = g_af;
    for (int i = 0; i < 5; i++) SmoothTo(g_b[i], clampf(a.bands[i] * S.sens, 0, 1.5f), dt, 30, 7);
    SmoothTo(g_lvl, clampf(a.level * S.sens, 0, 1.2f), dt, 20, 5);
    for (int i = 0; i < 64; i++) SmoothTo(g_spec[i], clampf(a.spec[i] * (.7f + .3f * S.sens), 0, 1), dt, 40, 6);
    for (int i = 0; i < 4; i++) SmoothTo(g_edge[i], a.silent ? 1.f : a.edge[i], dt, 12, 5);
    SmoothTo(g_pan, a.pan, dt, 6, 6);
    g_flow += dt * S.speed * (0.35f + 0.9f * g_lvl + 0.35f * g_b[0]);
    if (g_flow > 3600) g_flow -= 3600;

    if (a.beatCount != g_beatSeen) { int nb = a.beatCount - g_beatSeen; g_beatSeen = a.beatCount; if (nb > 0 && nb < 10) OnBeat(a.beatStrength); }
    if (a.dropCount != g_dropSeen) {
        g_dropSeen = a.dropCount; g_drop = 1.f;
        if (S.autoDJ) RandomEffect();
        if (S.palChange == 1) ApplyPaletteSetting(true);
    }
    if (a.songCount != g_songSeen) {
        g_songSeen = a.songCount;
        if (S.autoDJ) RandomEffect();
        if (S.palChange == 4) ApplyPaletteSetting(true);
    }
    if (!a.silent) g_lastSound = now;
    bool playing = now - g_lastSound < 2.5;
    if (S.palChange == 3 && playing && g_time - g_lastPalTime > 30) { g_lastPalTime = g_time; ApplyPaletteSetting(true); }
    if (S.palChange != 3) g_lastPalTime = g_time;
    if (S.autoDJ && playing && g_time - g_lastSwitch > 75) RandomEffect();
    if (g_showcase && g_time - g_lastSwitch > 8) SetEffect(S.effect + 1, false);

    g_pulse *= expf(-dt * (S.safe ? 4.f : 7.f));
    g_drop *= expf(-dt * 2.f);
    g_beatAge = std::min(g_beatAge + dt, 10.f);
    for (auto& b : g_beats) b.age = std::min(b.age + dt, 99.f);
    for (int i = 0; i < 4; i++) for (int k = 0; k < 3; k++) g_palCur[i][k] += (g_palTgt[i][k] - g_palCur[i][k]) * (1.f - expf(-dt * 1.3f));
    if (g_mix > 0.f) { g_mix += dt / 1.4f; if (g_mix >= 1.f) { g_mix = 0.f; g_effA = g_effB; } }

    float target = 0.f;
    if (S.enabled) target = playing ? 1.f : (S.idle == 0 ? 0.f : S.idle == 1 ? 0.3f : 1.f);
    SmoothTo(g_master, target, dt, 3.f, 1.2f);
}

static void DrawOverlay(const Overlay& o, ID3D11RenderTargetView* rtv, float bright) {
    CB c; FillCB(c, o, bright);
    D3D11_MAPPED_SUBRESOURCE ms;
    if (SUCCEEDED(g_ctx->Map(g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) { memcpy(ms.pData, &c, sizeof(c)); g_ctx->Unmap(g_cb, 0); }
    g_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)o.sw, (float)o.sh, 0, 1 };
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->VSSetShader(g_vs, nullptr, 0);
    g_ctx->PSSetShader(g_ps, nullptr, 0);
    g_ctx->PSSetConstantBuffers(0, 1, &g_cb);
    g_ctx->Draw(3, 0);
}

static void Frame(double now) {
    float dt = (float)std::min(0.1, now - g_last);
    Update(now);
    static double lastFs = 0, lastTop = 0; static HMONITOR fsMon = nullptr;
    if (now - lastFs > 0.5) { lastFs = now; fsMon = S.hideFS ? FullscreenMonitor() : nullptr; }
    bool reTop = now - lastTop > 2.0; if (reTop) lastTop = now;

    for (auto& o : g_ov) {
        SmoothTo(o.fsFade, o.mon == fsMon ? 0.f : 1.f, dt, 3.f, 6.f);
        float bright = S.bright * g_master * o.fsFade;
        if (bright < 0.004f) {
            if (!o.blank) { // clear once, then hide the window: zero GPU work while idle
                float z[4] = { 0, 0, 0, 0 }; g_ctx->ClearRenderTargetView(o.rtv, z);
                o.sc->Present(0, 0); o.blank = true;
            }
            if (o.shown) { ShowWindow(o.hwnd, SW_HIDE); o.shown = false; }
            continue;
        }
        o.blank = false;
        if (!o.shown) { ShowWindow(o.hwnd, SW_SHOWNOACTIVATE); o.shown = true; reTop = true; }
        if (reTop) SetWindowPos(o.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        DrawOverlay(o, o.rtv, bright);
        HRESULT hr = o.sc->Present(0, 0);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) g_deviceLost = true;
    }
}

// =====================================================================================
// Tray, menu, hotkeys, startup
// =====================================================================================
enum {
    ID_TOGGLE = 100, ID_EXIT, ID_AUTODJ, ID_SAFE, ID_HIDEFS, ID_STARTUP, ID_ALLMON, ID_RANDOM, ID_NEWPAL, ID_OPENINI, ID_RELOAD, ID_HELP, ID_SHOWCASE,
    ID_FX = 1000, ID_PAL = 1100, ID_BRIGHT = 1200, ID_THICK = 1300, ID_SPEED = 1400, ID_SENS = 1500, ID_SPATIAL = 1600, ID_SOFT = 1700,
    ID_SIDE = 1800, ID_IDLE = 1900, ID_PALCHG = 2000, ID_POOL = 2100, ID_QUAL = 2200, ID_FPS = 2300, ID_SAT = 2400, ID_CORNER = 2500,
};
enum { HK_TOGGLE = 1, HK_NEXT, HK_PREV, HK_BUP, HK_BDOWN, HK_PAL, HK_RANDOM, HK_DJ, HK_THICK, HK_THIN };

static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static bool StartupEnabled() {
    HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    bool on = RegQueryValueExW(k, L"AuraEdge", nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(k); return on;
}
static void SetStartup(bool on) {
    HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH);
        std::wstring v = L"\"" + std::wstring(p) + L"\"";
        RegSetValueExW(k, L"AuraEdge", 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    } else RegDeleteValueW(k, L"AuraEdge");
    RegCloseKey(k);
}

static std::wstring LayoutName(int ch, unsigned mask) {
    if (ch <= 0) return L"no output device";
    if (ch == 1) return L"Mono";
    if (ch == 2) return L"Stereo";
    int top = 0, lfe = (mask & 0x8) ? 1 : 0, all = 0;
    for (int b = 0; b < 32; b++) if (mask & (1u << b)) { all++; if (b >= 11 && b <= 17) top++; }
    if (!mask) { wchar_t s[32]; swprintf(s, 32, L"%d channels", ch); return s; }
    wchar_t s[80];
    if (top) swprintf(s, 80, L"%d.%d.%d surround (Atmos layout)", all - top - lfe, lfe, top);
    else swprintf(s, 80, L"%d.%d surround", all - lfe, lfe);
    return s;
}

template <size_t K> static int Nearest(const float (&arr)[K], float v) {
    int best = 0; for (size_t i = 1; i < K; i++) if (fabsf(arr[i] - v) < fabsf(arr[best] - v)) best = (int)i; return best;
}
template <size_t K> static HMENU OptMenu(UINT base, const float (&vals)[K], const wchar_t* const* names, float cur) {
    HMENU m = CreatePopupMenu(); int sel = Nearest(vals, cur);
    for (size_t i = 0; i < K; i++) AppendMenuW(m, MF_STRING | ((int)i == sel ? MF_CHECKED : 0), base + (UINT)i, names[i]);
    return m;
}
static HMENU IdxMenu(UINT base, int n, const wchar_t* const* names, int cur) {
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < n; i++) AppendMenuW(m, MF_STRING | (i == cur ? MF_CHECKED : 0), base + i, names[i]);
    return m;
}

static void ShowMenu() {
    HMENU m = CreatePopupMenu();
    wchar_t st[200];
    std::wstring lay = LayoutName(g_af.channels, g_af.mask);
    if (!g_af.deviceOk) swprintf(st, 200, L"No audio output found");
    else if (g_af.silent) swprintf(st, 200, L"\x266A Waiting for sound  \x00B7  %ls", lay.c_str());
    else if (g_af.bpm > 0) swprintf(st, 200, L"\x266A Music  \x00B7  %ls  \x00B7  %.0f BPM", lay.c_str(), g_af.bpm);
    else swprintf(st, 200, L"\x266A Music  \x00B7  %ls", lay.c_str());
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, st);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (S.enabled ? MF_CHECKED : 0), ID_TOGGLE, L"Glow on\tCtrl+Alt+G");

    HMENU fxm = CreatePopupMenu();
    for (const auto& g : kGroups) {
        AppendMenuW(fxm, MF_STRING | MF_GRAYED, 0, g.name);
        for (int i = 0; i < g.n; i++) {
            std::wstring s = L"    "; s += kEffects[g.ids[i]];
            AppendMenuW(fxm, MF_STRING | (g.ids[i] == S.effect ? MF_CHECKED : 0), ID_FX + g.ids[i], s.c_str());
        }
    }
    AppendMenuW(m, MF_POPUP, (UINT_PTR)fxm, L"Effect");

    HMENU pm = CreatePopupMenu();
    AppendMenuW(pm, MF_STRING | (S.palette == -1 ? MF_CHECKED : 0), ID_PAL + 0, L"Match the effect");
    AppendMenuW(pm, MF_STRING | (S.palette == -2 ? MF_CHECKED : 0), ID_PAL + 1, L"Random harmony (endless)");
    AppendMenuW(pm, MF_SEPARATOR, 0, nullptr);
    for (int i = 0; i < NPAL; i++) AppendMenuW(pm, MF_STRING | (S.palette == i ? MF_CHECKED : 0), ID_PAL + 2 + i, kPals[i].name);
    AppendMenuW(pm, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(pm, MF_POPUP, (UINT_PTR)IdxMenu(ID_PALCHG, 5, kPalChgN, S.palChange), L"Change colours");
    AppendMenuW(pm, MF_POPUP, (UINT_PTR)OptMenu(ID_SAT, kSat, kSatN, S.sat), L"Colour strength");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)pm, L"Colours");

    HMENU dj = CreatePopupMenu();
    AppendMenuW(dj, MF_STRING | (S.autoDJ ? MF_CHECKED : 0), ID_AUTODJ, L"Auto DJ on (switch on drops / new songs)\tCtrl+Alt+D");
    AppendMenuW(dj, MF_SEPARATOR, 0, nullptr);
    for (int i = 0; i < 5; i++) AppendMenuW(dj, MF_STRING | (S.djPool == i ? MF_CHECKED : 0), ID_POOL + i, kPoolNames[i]);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)dj, L"Auto DJ");
    AppendMenuW(dj, MF_STRING | (g_showcase ? MF_CHECKED : 0), ID_SHOWCASE, L"Showcase: tour all effects (8 s each)");
    AppendMenuW(m, MF_STRING, ID_RANDOM, L"Surprise me\tCtrl+Alt+R");
    AppendMenuW(m, MF_STRING, ID_NEWPAL, L"New colours\tCtrl+Alt+P");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);

    HMENU look = CreatePopupMenu();
    AppendMenuW(look, MF_POPUP, (UINT_PTR)OptMenu(ID_BRIGHT, kBright, kBrightN, S.bright), L"Brightness\tCtrl+Alt+Up/Down");
    AppendMenuW(look, MF_POPUP, (UINT_PTR)OptMenu(ID_THICK, kThick, kThickN, S.thick), L"Thickness\tCtrl+Alt+PgUp/PgDn");
    AppendMenuW(look, MF_POPUP, (UINT_PTR)OptMenu(ID_SOFT, kSoft, kSoftN, S.soft), L"Softness");
    AppendMenuW(look, MF_POPUP, (UINT_PTR)OptMenu(ID_SPEED, kSpeed, kSpeedN, S.speed), L"Motion speed");
    AppendMenuW(look, MF_POPUP, (UINT_PTR)OptMenu(ID_CORNER, kCorner, kCornerN, S.corner), L"Corners");
    HMENU sides = CreatePopupMenu();
    for (int i = 0; i < 4; i++) AppendMenuW(sides, MF_STRING | ((S.sides >> i) & 1 ? MF_CHECKED : 0), ID_SIDE + i, kSideN[i]);
    AppendMenuW(look, MF_POPUP, (UINT_PTR)sides, L"Edges");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)look, L"Look");

    HMENU snd = CreatePopupMenu();
    AppendMenuW(snd, MF_POPUP, (UINT_PTR)OptMenu(ID_SENS, kSens, kSensN, S.sens), L"Sensitivity");
    AppendMenuW(snd, MF_POPUP, (UINT_PTR)OptMenu(ID_SPATIAL, kSpatial, kSpatialN, S.spatial), L"Surround / Dolby spatial");
    AppendMenuW(snd, MF_POPUP, (UINT_PTR)IdxMenu(ID_IDLE, 3, kIdleN, S.idle), L"When silent");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)snd, L"Sound");

    HMENU sys = CreatePopupMenu();
    AppendMenuW(sys, MF_STRING | (S.allMon ? MF_CHECKED : 0), ID_ALLMON, L"All monitors");
    AppendMenuW(sys, MF_STRING | (S.hideFS ? MF_CHECKED : 0), ID_HIDEFS, L"Hide during fullscreen games / videos");
    AppendMenuW(sys, MF_STRING | (S.safe ? MF_CHECKED : 0), ID_SAFE, L"Gentle mode (no fast flashing)");
    AppendMenuW(sys, MF_POPUP, (UINT_PTR)OptMenu(ID_QUAL, kQual, kQualN, S.quality), L"Quality");
    AppendMenuW(sys, MF_POPUP, (UINT_PTR)OptMenu(ID_FPS, kFps, kFpsN, S.fps), L"Frame rate");
    AppendMenuW(sys, MF_STRING | (StartupEnabled() ? MF_CHECKED : 0), ID_STARTUP, L"Start with Windows");
    AppendMenuW(sys, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(sys, MF_STRING, ID_OPENINI, L"Open settings file");
    AppendMenuW(sys, MF_STRING, ID_RELOAD, L"Reload settings");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sys, L"System");
    AppendMenuW(m, MF_STRING, ID_HELP, L"Hotkeys...");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_EXIT, L"Exit");

    POINT pt; GetCursorPos(&pt);
    SetForegroundWindow(g_main);
    TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g_main, nullptr);
    PostMessageW(g_main, WM_NULL, 0, 0);
    DestroyMenu(m);
}

static void Command(UINT id) {
    bool rebuild = false;
    if (id == ID_TOGGLE) S.enabled = !S.enabled;
    else if (id == ID_EXIT) { PostQuitMessage(0); return; }
    else if (id == ID_AUTODJ) { S.autoDJ = !S.autoDJ; g_lastSwitch = g_time; }
    else if (id == ID_SHOWCASE) { g_showcase = !g_showcase; g_lastSwitch = g_time; }
    else if (id == ID_SAFE) S.safe = !S.safe;
    else if (id == ID_HIDEFS) S.hideFS = !S.hideFS;
    else if (id == ID_ALLMON) { S.allMon = !S.allMon; rebuild = true; }
    else if (id == ID_STARTUP) SetStartup(!StartupEnabled());
    else if (id == ID_RANDOM) { RandomEffect(); ApplyPaletteSetting(true); }
    else if (id == ID_NEWPAL) ApplyPaletteSetting(true);
    else if (id == ID_OPENINI) { SaveSettings(); ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + g_ini + L"\"").c_str(), nullptr, SW_SHOWNORMAL); return; }
    else if (id == ID_RELOAD) { float q = S.quality; int am = S.allMon; LoadSettings(); SetEffect(S.effect, false); rebuild = q != S.quality || am != S.allMon; }
    else if (id == ID_HELP) {
        MessageBoxW(nullptr,
            L"Ctrl+Alt+G\tGlow on / off\n"
            L"Ctrl+Alt+Right / Left\tNext / previous effect\n"
            L"Ctrl+Alt+Up / Down\tBrighter / dimmer\n"
            L"Ctrl+Alt+PgUp / PgDn\tThicker / thinner\n"
            L"Ctrl+Alt+P\tNew colours\n"
            L"Ctrl+Alt+R\tSurprise me (random effect + colours)\n"
            L"Ctrl+Alt+D\tAuto DJ on / off\n\n"
            L"Right-click the tray icon for every setting.",
            L"Aura Edge hotkeys", MB_OK | MB_ICONINFORMATION | MB_TOPMOST);
        return;
    }
    else if (id >= ID_FX && id < ID_FX + NFX) { SetEffect(id - ID_FX, false); }
    else if (id >= ID_PAL && id < ID_PAL + 2 + NPAL) { S.palette = id == ID_PAL ? -1 : id == ID_PAL + 1 ? -2 : (int)(id - ID_PAL - 2); ApplyPaletteSetting(S.palette == -2); }
    else if (id >= ID_BRIGHT && id < ID_BRIGHT + 7) S.bright = kBright[id - ID_BRIGHT];
    else if (id >= ID_THICK && id < ID_THICK + 5) S.thick = kThick[id - ID_THICK];
    else if (id >= ID_SPEED && id < ID_SPEED + 5) S.speed = kSpeed[id - ID_SPEED];
    else if (id >= ID_SENS && id < ID_SENS + 5) S.sens = kSens[id - ID_SENS];
    else if (id >= ID_SPATIAL && id < ID_SPATIAL + 4) S.spatial = kSpatial[id - ID_SPATIAL];
    else if (id >= ID_SOFT && id < ID_SOFT + 4) S.soft = kSoft[id - ID_SOFT];
    else if (id >= ID_SAT && id < ID_SAT + 4) S.sat = kSat[id - ID_SAT];
    else if (id >= ID_CORNER && id < ID_CORNER + 3) S.corner = kCorner[id - ID_CORNER];
    else if (id >= ID_SIDE && id < ID_SIDE + 4) { S.sides ^= 1 << (id - ID_SIDE); if (!S.sides) S.sides = 1 << (id - ID_SIDE); }
    else if (id >= ID_IDLE && id < ID_IDLE + 3) S.idle = id - ID_IDLE;
    else if (id >= ID_PALCHG && id < ID_PALCHG + 5) S.palChange = id - ID_PALCHG;
    else if (id >= ID_POOL && id < ID_POOL + 5) S.djPool = id - ID_POOL;
    else if (id >= ID_QUAL && id < ID_QUAL + 3) { S.quality = kQual[id - ID_QUAL]; rebuild = true; }
    else if (id >= ID_FPS && id < ID_FPS + 3) S.fps = kFps[id - ID_FPS];
    else return;
    SaveSettings(); UpdateTip();
    if (rebuild) g_needRebuild = true;
}

static void Hotkey(int id) {
    switch (id) {
    case HK_TOGGLE: S.enabled = !S.enabled; break;
    case HK_NEXT: SetEffect(S.effect + 1, false); break;
    case HK_PREV: SetEffect(S.effect - 1, false); break;
    case HK_BUP: S.bright = clampf(S.bright + .1f, .1f, 2.f); break;
    case HK_BDOWN: S.bright = clampf(S.bright - .1f, .1f, 2.f); break;
    case HK_PAL: ApplyPaletteSetting(true); break;
    case HK_RANDOM: RandomEffect(); ApplyPaletteSetting(true); break;
    case HK_DJ: S.autoDJ = !S.autoDJ; g_lastSwitch = g_time; break;
    case HK_THICK: S.thick = clampf(S.thick * 1.2f, .01f, .25f); break;
    case HK_THIN: S.thick = clampf(S.thick / 1.2f, .01f, .25f); break;
    }
    SaveSettings(); UpdateTip();
}

static HICON MakeIcon() {
    const int Sz = 32;
    BITMAPV5HEADER bi = {}; bi.bV5Size = sizeof(bi); bi.bV5Width = Sz; bi.bV5Height = -Sz; bi.bV5Planes = 1; bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS; bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00; bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
    HDC dc = GetDC(nullptr); void* bits = nullptr;
    HBITMAP col = CreateDIBSection(dc, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    if (!col) return LoadIcon(nullptr, IDI_APPLICATION);
    uint32_t* px = (uint32_t*)bits;
    for (int y = 0; y < Sz; y++) for (int x = 0; x < Sz; x++) {
        float fx = x + .5f - 16, fy = y + .5f - 16, r = 7.f;
        float qx = fabsf(fx) - 12 + r, qy = fabsf(fy) - 12 + r;
        float sd = sqrtf(std::max(qx, 0.f) * std::max(qx, 0.f) + std::max(qy, 0.f) * std::max(qy, 0.f)) + std::min(std::max(qx, qy), 0.f) - r;
        float ring = expf(-sd * sd / 3.5f) + (sd < 0 ? .25f * expf(sd / 4.f) : 0.f);
        float ang = atan2f(fy, fx) / 6.2831853f + .5f;
        float c[3]; HsvToRgb(.78f + ang * .45f, .55f, 1.f, c);
        float a = clampf(ring, 0, 1);
        px[y * Sz + x] = ((uint32_t)(a * 255) << 24) | ((uint32_t)(c[0] * 255) << 16) | ((uint32_t)(c[1] * 255) << 8) | (uint32_t)(c[2] * 255);
    }
    HBITMAP mask = CreateBitmap(Sz, Sz, 1, 1, nullptr);
    ICONINFO ii = { TRUE, 0, 0, mask, col };
    HICON h = CreateIconIndirect(&ii);
    DeleteObject(col); DeleteObject(mask);
    return h;
}

static void AddTray() {
    g_nid.cbSize = sizeof(g_nid); g_nid.hWnd = g_main; g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP; g_nid.uCallbackMessage = WM_APP + 1;
    if (!g_nid.hIcon) g_nid.hIcon = MakeIcon();
    wcscpy(g_nid.szTip, L"Aura Edge");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    UpdateTip();
}

static LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_APP + 1) {
        if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_LBUTTONUP || LOWORD(l) == WM_CONTEXTMENU) ShowMenu();
        else if (LOWORD(l) == WM_MBUTTONUP) Hotkey(HK_NEXT);
        return 0;
    }
    if (m == g_taskbarMsg && g_taskbarMsg) { AddTray(); return 0; }
    switch (m) {
    case WM_COMMAND: Command(LOWORD(w)); return 0;
    case WM_HOTKEY: Hotkey((int)w); return 0;
    case WM_DISPLAYCHANGE: case WM_DPICHANGED: case WM_SETTINGCHANGE:
        if (m != WM_SETTINGCHANGE || w == SPI_SETWORKAREA) g_needRebuild = true;
        return 0;
    case WM_ENDSESSION: if (w) SaveSettings(); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// =====================================================================================
// Offline renderer for testing (the real GPU shader, fed from a WAV file):
//   AuraEdge --render <wav> <effect> <seconds> <w> <h> <fps> <outFromSec> [stats] [seed=N] [pal=N]
// Writes raw premultiplied BGRA frames, or one stats line per frame, to stdout.
// =====================================================================================
static bool LoadWav(const wchar_t* path, std::vector<float>& pcm, int& sr, int& ch) {
    FILE* f = _wfopen(path, L"rb"); if (!f) return false;
    std::vector<uint8_t> d; uint8_t tmp[65536]; size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) d.insert(d.end(), tmp, tmp + n);
    fclose(f);
    if (d.size() < 44 || memcmp(d.data(), "RIFF", 4) || memcmp(d.data() + 8, "WAVE", 4)) return false;
    int fmt = 0, bits = 0; size_t p = 12; const uint8_t* data = nullptr; uint32_t dlen = 0;
    while (p + 8 <= d.size()) {
        uint32_t len; memcpy(&len, &d[p + 4], 4);
        if (!memcmp(&d[p], "fmt ", 4)) {
            uint16_t tag, c, b; uint32_t s;
            memcpy(&tag, &d[p + 8], 2); memcpy(&c, &d[p + 10], 2); memcpy(&s, &d[p + 12], 4); memcpy(&b, &d[p + 22], 2);
            fmt = tag; ch = c; sr = (int)s; bits = b;
            if (tag == 0xFFFE && len >= 40) { uint16_t sub; memcpy(&sub, &d[p + 8 + 24], 2); fmt = sub; }
        } else if (!memcmp(&d[p], "data", 4)) { data = &d[p + 8]; dlen = (uint32_t)std::min<size_t>(len, d.size() - p - 8); }
        p += 8 + (size_t)len + (len & 1);
    }
    if (!data || ch <= 0 || bits < 16) return false;
    int bps = bits / 8; size_t count = dlen / bps;
    pcm.resize(count);
    for (size_t i = 0; i < count; i++) {
        const uint8_t* s = data + i * bps;
        if (fmt == 3 && bps == 4) { float v; memcpy(&v, s, 4); pcm[i] = v; }
        else if (bps == 2) { int16_t v; memcpy(&v, s, 2); pcm[i] = v / 32768.f; }
        else if (bps == 3) { int v = (s[0] << 8) | (s[1] << 16) | (s[2] << 24); pcm[i] = (v >> 8) / 8388608.f; }
        else if (bps == 4) { int32_t v; memcpy(&v, s, 4); pcm[i] = v / 2147483648.f; }
    }
    return true;
}

static int RunOffline(int argc, wchar_t** argv) {
    if (argc < 9) return 2;
    std::vector<float> pcm; int sr = 0, ch = 0;
    if (!LoadWav(argv[2], pcm, sr, ch)) return 3;
    int effect = _wtoi(argv[3]); float seconds = (float)_wtof(argv[4]);
    int W = _wtoi(argv[5]), H = _wtoi(argv[6]), fps = _wtoi(argv[7]); float outFrom = (float)_wtof(argv[8]);
    bool stats = false; int pal = -1;
    for (int i = 9; i < argc; i++) {
        std::wstring a = argv[i];
        if (a == L"stats") stats = true;
        else if (a.rfind(L"seed=", 0) == 0) g_rng.seed((unsigned)_wtoi(a.c_str() + 5));
        else if (a.rfind(L"pal=", 0) == 0) pal = _wtoi(a.c_str() + 4);
        else if (a.rfind(L"bright=", 0) == 0) S.bright = (float)_wtof(a.c_str() + 7);
        else if (a.rfind(L"safe=", 0) == 0) S.safe = _wtoi(a.c_str() + 5);
    }
    if (!InitDevice()) return 4;
    D3D11_TEXTURE2D_DESC td = {}; td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *rt = nullptr, *stg = nullptr; ID3D11RenderTargetView* rtv = nullptr;
    g_dev->CreateTexture2D(&td, nullptr, &rt);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    g_dev->CreateTexture2D(&td, nullptr, &stg);
    if (!rt || !stg) return 5;
    g_dev->CreateRenderTargetView(rt, nullptr, &rtv);
    S.effect = g_effA = g_effB = std::max(0, std::min(NFX - 1, effect)); S.autoDJ = 0; S.palette = pal; S.palChange = 0;
    ApplyPaletteSetting(false); memcpy(g_palCur, g_palTgt, sizeof(g_palCur));
    g_audio.offlineInit(sr, ch);
    Overlay o; o.sw = W; o.sh = H;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    int frames = (int)(seconds * fps); size_t pos = 0; int spf = sr / fps;
    std::vector<uint8_t> img((size_t)W * 4 * H);
    g_last = 0;
    for (int i = 0; i < frames; i++) {
        size_t avail = pcm.size() / ch - pos; int n = (int)std::min<size_t>(spf, avail);
        if (n > 0) g_audio.offlineFeed(&pcm[pos * ch], n); else g_audio.offlineFeed(nullptr, spf);
        pos += n;
        Update((double)(i + 1) / fps);
        float z[4] = { 0, 0, 0, 0 }; g_ctx->ClearRenderTargetView(rtv, z);
        float bright = S.bright * g_master;
        if (bright >= 0.004f) DrawOverlay(o, rtv, bright);
        if ((float)i / fps + 1e-4f < outFrom) continue;
        g_ctx->CopyResource(stg, rt);
        D3D11_MAPPED_SUBRESOURCE ms;
        if (FAILED(g_ctx->Map(stg, 0, D3D11_MAP_READ, 0, &ms))) return 6;
        for (int y = 0; y < H; y++) memcpy(&img[(size_t)y * W * 4], (uint8_t*)ms.pData + (size_t)y * ms.RowPitch, (size_t)W * 4);
        g_ctx->Unmap(stg, 0);
        DWORD wr;
        if (stats) {
            int maxA = 0; float maxDepth = 0; double sumA = 0; long cnt = 0; float k = 1080.f / H;
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                int a = img[((size_t)y * W + x) * 4 + 3];
                float dep = (float)std::min(std::min(x, W - 1 - x), std::min(y, H - 1 - y)) * k;
                if (dep < 40) { sumA += a; cnt++; }
                if (a > 2) { maxA = std::max(maxA, a); maxDepth = std::max(maxDepth, dep); }
            }
            char line[160];
            int len = snprintf(line, sizeof(line), "%d %.4f %.1f %.4f %.3f %d\n", i, maxA / 255.f, maxDepth, cnt ? sumA / cnt / 255.0 : 0.0, g_master, g_af.beatCount);
            WriteFile(out, line, len, &wr, nullptr);
        } else WriteFile(out, img.data(), (DWORD)img.size(), &wr, nullptr);
    }
    return 0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int) {
    if (cmd && wcsstr(cmd, L"--showcase")) g_showcase = true;
    g_inst = inst;
    {
        int argc = 0; wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argc >= 2 && !wcscmp(argv[1], L"--render")) {
            wchar_t appdata[MAX_PATH] = {};
            SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appdata);
            g_dir = std::wstring(appdata) + L"\\AuraEdge"; CreateDirectoryW(g_dir.c_str(), nullptr);
            g_log = g_dir + L"\\render-log.txt";
            return RunOffline(argc, argv);
        }
    }
    HANDLE single = CreateMutexW(nullptr, TRUE, L"AuraEdge.SingleInstance.v1");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"Aura Edge is already running.\nRight-click its icon in the tray to change effects.", L"Aura Edge", MB_OK | MB_ICONINFORMATION);
        return 0;
    }
    { // per-monitor DPI so the glow covers real pixels
        typedef BOOL(WINAPI * PFN)(HANDLE);
        auto f = (PFN)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext");
        if (!f || !f((HANDLE)-4)) SetProcessDPIAware();
    }
    wchar_t appdata[MAX_PATH] = {};
    SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appdata);
    g_dir = std::wstring(appdata) + L"\\AuraEdge"; CreateDirectoryW(g_dir.c_str(), nullptr);
    g_ini = g_dir + L"\\settings.ini"; g_log = g_dir + L"\\log.txt";
    { FILE* f = _wfopen(g_log.c_str(), L"w"); if (f) fclose(f); }
    LoadSettings();
    if (GetFileAttributesW(g_ini.c_str()) == INVALID_FILE_ATTRIBUTES) SaveSettings();

    WNDCLASSEXW wc = { sizeof(wc) }; wc.lpfnWndProc = OverlayProc; wc.hInstance = inst; wc.lpszClassName = L"AuraEdgeOverlay"; wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    WNDCLASSEXW mc = { sizeof(mc) }; mc.lpfnWndProc = MainProc; mc.hInstance = inst; mc.lpszClassName = L"AuraEdgeMain";
    RegisterClassExW(&mc);
    g_main = CreateWindowExW(WS_EX_TOOLWINDOW, L"AuraEdgeMain", L"Aura Edge", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    g_taskbarMsg = RegisterWindowMessageW(L"TaskbarCreated");

    if (!InitDevice() || !CreateOverlays()) {
        MessageBoxW(nullptr, (L"Aura Edge could not start the graphics.\nDetails: " + g_log).c_str(), L"Aura Edge", MB_OK | MB_ICONERROR);
        return 1;
    }
    timeBeginPeriod(1);
    g_audio.start();
    g_effA = g_effB = S.effect;
    ApplyPaletteSetting(false);
    memcpy(g_palCur, g_palTgt, sizeof(g_palCur));
    AddTray();
    const UINT MOD = MOD_CONTROL | MOD_ALT | 0x4000 /*MOD_NOREPEAT*/;
    RegisterHotKey(g_main, HK_TOGGLE, MOD, 'G');
    RegisterHotKey(g_main, HK_NEXT, MOD, VK_RIGHT);
    RegisterHotKey(g_main, HK_PREV, MOD, VK_LEFT);
    RegisterHotKey(g_main, HK_BUP, MOD_CONTROL | MOD_ALT, VK_UP);
    RegisterHotKey(g_main, HK_BDOWN, MOD_CONTROL | MOD_ALT, VK_DOWN);
    RegisterHotKey(g_main, HK_PAL, MOD, 'P');
    RegisterHotKey(g_main, HK_RANDOM, MOD, 'R');
    RegisterHotKey(g_main, HK_DJ, MOD, 'D');
    RegisterHotKey(g_main, HK_THICK, MOD_CONTROL | MOD_ALT, VK_PRIOR);
    RegisterHotKey(g_main, HK_THIN, MOD_CONTROL | MOD_ALT, VK_NEXT);

    g_last = NowSec();
    double next = g_last;
    bool running = true;
    while (running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { running = false; break; }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if (!running) break;
        if (g_deviceLost) {
            Log("device lost, recreating"); g_deviceLost = false;
            DestroyDevice(); Sleep(200);
            if (!InitDevice() || !CreateOverlays()) { Sleep(1000); g_deviceLost = true; continue; }
        } else if (g_needRebuild) { g_needRebuild = false; DestroyOverlays(); CreateOverlays(); }
        double now = NowSec();
        bool idle = g_master < 0.004f; // nothing visible: tick slowly, just listen
        double frameDt = 1.0 / (idle ? 15.0 : (double)S.fps);
        if (now >= next) {
            Frame(now);
            next += frameDt; if (next < now) next = now + frameDt;
        }
        double waitMs = (next - NowSec()) * 1000.0;
        if (waitMs > 0.5) MsgWaitForMultipleObjectsEx(0, nullptr, (DWORD)waitMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    SaveSettings();
    g_audio.stop();
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    DestroyDevice();
    timeEndPeriod(1);
    if (single) CloseHandle(single);
    return 0;
}
