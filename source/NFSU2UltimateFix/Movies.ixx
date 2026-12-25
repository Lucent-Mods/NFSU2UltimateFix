module;

#include <stdafx.h>
#include <d3d9.h>
#pragma push_macro("_WIN32_WINNT")
#pragma push_macro("WINVER")
#undef _WIN32_WINNT
#undef WINVER
#define _WIN32_WINNT 0x0A00                     // Source Reader and XAudio2 2.9 need Windows 10 / 11 headers; the rest of the project targets older Windows
#define WINVER 0x0A00
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <xaudio2.h>
#include <d3d11.h>
#pragma pop_macro("WINVER")
#pragma pop_macro("_WIN32_WINNT")
#include <deque>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <thread>
#include <atomic>
#include <vector>
#include <string>
#include <filesystem>
#include <memory>
#include <wrl/client.h>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "xaudio2.lib")
#pragma comment(lib, "d3d11.lib")

export module Movies;

import ComVars;
import Diagnostics;

// MP4 movies ([MOVIES] MP4Movies = 1, off by default)
// A film with <name>.mp4 next to its MOVIES\<name>.vp6 plays the MP4 through Media Foundation (H.264 / AAC, decoded on
// a separate thread) and XAudio2. Every other film uses the game's VP6 player.
// The game's movie flow is kept:
//  1. MovieStart 0x566020 (SkipMovies, player object 0x138 bytes at [0x8383A4], the playlist) is untouched.
//  2. Player::Open 0x54BF70 (thiscall: name, 2nd arg -> +0x20, border flag -> +0x0C; ret 0xC)
//     - For an MP4 the fix's reader opens instead. The player object gets only the fields the game reads:
//       +0x0C border = 0 (FEMovie 0x5369C3 insets the UVs with it), +0x20, +0x24 -> the name at +0x35,
//       +0x2C = no EA AV object (so the tear down 0x6FEB46 is skipped), +0x34 = 1 (first frame pending).
//  3. Player::Update 0x531DF0 (thiscall, returns true at the end)
//     - The first call builds the MovieTexture the way 0x5CEDE0 does from 0x5CEE80 on: TextureInfo 0x871B94 through
//       0x48B220 / 0x5CE170, at the MP4's size, without a RealGraph shape (its free in 0x5CD1A0 is skipped for 0).
//     - Later calls copy the newest frame due by the sound clock into [0x871BAC] (LockRect, row by row, alpha 0xFF).
//  4. End, clean up (0x5CD1A0, player free), FEMSG_MOVIE_FINISHED and the replay's joylog end bit stay the game's
//     (Service 0x5660F0). MovieStop 0x511BC0 (skip / screen change) stops the MP4 reader and voice first.
//  5. FEMovie 0x536850 sets the texture's vertical extent to height / next power of two (0x53695D..0x5369C8).
//     For a 2160-line film that is 0.53, so half the picture would be stretched over the screen.
//     The fix's texture is exactly the film's height, so the value is forced to 1.0 (mid hook 0x5369EC, [esp+0x10]).
//     VP6 films get height / the texture's real height, which is the game's value for its own films and right for HD films.
namespace MV
{
    using Microsoft::WRL::ComPtr;
    constexpr uintptr_t kOpen = 0x54BF70, kUpdate = 0x531DF0, kStop = 0x511BC0;
    constexpr uintptr_t kHolder = 0x8385C0, kTexInfo = 0x871B94, kD3DTex = 0x871BAC, kFreeHolder = 0x8709E8;
    constexpr uintptr_t kTexBuild = 0x48B220, kTexCreate = 0x5CE170, kTexName = 0x7A4124, kStamp = 0x5764B0;
    constexpr uintptr_t kRgA = 0x6F625D, kRgB = 0x6F62E3;

    bool bEnabled = false;
    SafetyHookInline shOpen, shUpdate, shStop;
    SafetyHookMid shUV;
    constexpr uintptr_t kUV = 0x5369EC;

    struct Frame { LONGLONG pts; std::vector<uint32_t> px; };

    struct Player : IXAudio2VoiceCallback
    {
        // COM objects as ComPtr; Close() lets them go in the order the film needs (voice, XAudio2, reader, D3D11).
        // The two voices are no COM objects (DestroyVoice).
        ComPtr<IMFSourceReader> reader;
        ComPtr<IXAudio2> xa;
        IXAudio2MasteringVoice* master = nullptr;
        IXAudio2SourceVoice* voice = nullptr;
        UINT32 w = 0, h = 0, rate = 0, channels = 0;
        UINT32 codedH = 0;                              // the decoded frame's height before the display crop (rows in the buffer)
        LONG stride = 0;                                // MF_MT_DEFAULT_STRIDE (negative: bottom-up rows) for a plain buffer
        // Hardware path: a separate D3D11 device, used only by Media Foundation (DXVA decoding + colour conversion on the GPU).
        // The decoded picture comes back through a staging texture. Without such a device the software path is used.
        ComPtr<ID3D11Device> dev;
        ComPtr<ID3D11DeviceContext> ctx;
        ComPtr<IMFDXGIDeviceManager> dxgi;
        ComPtr<ID3D11Texture2D> staging;
        bool hw = false, allowHw = true;               // allowHw = false: retry on the CPU after the GPU open failed

        bool MakeDevice()
        {
            const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
            if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                         levels, UINT(std::size(levels)), D3D11_SDK_VERSION, &dev, nullptr, &ctx)))
                return false;
            ComPtr<ID3D10Multithread> mt;                   // Media Foundation and the staging copy share the context
            if (SUCCEEDED(ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);
            UINT token = 0;
            return SUCCEEDED(MFCreateDXGIDeviceManager(&token, &dxgi)) && SUCCEEDED(dxgi->ResetDevice(dev.Get(), token));
        }
        bool hasAudio = false, voiceStarted = false;
        std::thread worker;
        std::mutex m;
        std::condition_variable wake;                   // the worker waits on it: a frame shown, a sound buffer played, stop
        std::deque<Frame> frames;                       // decoded, by time; at most kQueue
        // Spare w * h frame buffers, under m. A frame's buffer comes back here once it is shown or skipped,
        // so a film allocates only as many as are in flight at once (queue + one being decoded + one shown).
        std::vector<std::vector<uint32_t>> spare;
        std::deque<std::vector<BYTE>> audio;            // submitted to the voice, freed in OnBufferEnd
        std::atomic<bool> stop{ false }, videoEnd{ false }, audioEnd{ false };
        std::atomic<bool> outOfMemory{ false };         // a frame buffer could not be allocated: the film stops
        std::atomic<int> queued{ 0 };
        LARGE_INTEGER qpf{}, t0{};                      // clock without sound
        double soundEndClock = -1.0; LARGE_INTEGER soundEndAt{};   // once the sound has played out, the clock runs on in real time
        std::vector<uint32_t> texPixels;                // the TextureInfo's pixel source (kept alive as long as the texture)
        bool textureMade = false;
        static constexpr size_t kQueue = 6;

        // IXAudio2VoiceCallback
        void STDMETHODCALLTYPE OnBufferEnd(void*) override { { std::lock_guard l(m); if (!audio.empty()) audio.pop_front(); --queued; } wake.notify_one(); }
        void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) override {}
        void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() override {}
        void STDMETHODCALLTYPE OnStreamEnd() override {}
        void STDMETHODCALLTYPE OnBufferStart(void*) override {}
        void STDMETHODCALLTYPE OnLoopEnd(void*) override {}
        void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT) override {}

        bool Open(const std::wstring& path)
        {
            ComPtr<IMFAttributes> attr;
            hw = allowHw && MakeDevice();
            MFCreateAttributes(&attr, 3);
            if (hw)
            {
                attr->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, dxgi.Get());
                attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
                attr->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);   // decoder + RGB32 conversion on the GPU
            }
            else attr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);          // H.264 -> RGB32 on the CPU
            const HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), attr.Get(), &reader);
            attr.Reset();
            if (FAILED(hr)) return false;
            reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
            reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
            ComPtr<IMFMediaType> vt;
            MFCreateMediaType(&vt);
            vt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            vt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            const bool videoOk = SUCCEEDED(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, vt.Get()));
            vt.Reset();
            if (!videoOk) return false;
            ComPtr<IMFMediaType> cur;
            if (FAILED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur))) return false;
            MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &w, &h);
            codedH = h;
            stride = LONG(MFGetAttributeUINT32(cur.Get(), MF_MT_DEFAULT_STRIDE, w * 4));
            MFVideoArea area = {};                      // H.264 codes 16-line blocks: 1080 of 1088 lines are the picture
            if (SUCCEEDED(cur->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr)) &&
                area.OffsetX.value == 0 && area.OffsetY.value == 0 && area.Area.cx > 0 && area.Area.cy > 0 &&
                UINT32(area.Area.cx) <= w && UINT32(area.Area.cy) <= h)
            {
                w = UINT32(area.Area.cx); h = UINT32(area.Area.cy);
            }
            cur.Reset();
            if (!w || !h) return false;

            if (SUCCEEDED(reader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE)))
            {
                ComPtr<IMFMediaType> at;
                MFCreateMediaType(&at);
                at->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                at->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
                at->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                if (SUCCEEDED(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, at.Get())) &&
                    SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, &cur)))
                {
                    rate = MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
                    channels = MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0);
                    cur.Reset();
                    WAVEFORMATEX wf = {};
                    wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = WORD(channels); wf.nSamplesPerSec = rate; wf.wBitsPerSample = 16;
                    wf.nBlockAlign = WORD(channels * 2); wf.nAvgBytesPerSec = rate * wf.nBlockAlign;
                    hasAudio = rate && channels && SUCCEEDED(XAudio2Create(&xa, 0, XAUDIO2_DEFAULT_PROCESSOR)) &&
                               SUCCEEDED(xa->CreateMasteringVoice(&master)) && SUCCEEDED(xa->CreateSourceVoice(&voice, &wf, 0, 2.0f, this));
                    if (hasAudio)
                    {
                        // The game's master volume: EAXSound [0x82B884] +0x38 -> AudioSettings (0x83AA28), +0 master 0..1.
                        if (const uint8_t* snd = Game::pEAXSound ? *Game::pEAXSound : nullptr)
                            if (const float* as = *reinterpret_cast<const float* const*>(snd + 0x38))
                                if (as[0] >= 0.0f && as[0] <= 1.0f) voice->SetVolume(as[0]);
                    }
                }
                at.Reset();
                if (!hasAudio) reader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, FALSE);
            }
            spare.reserve(kQueue + 2);                  // room for every buffer in flight: giving one back never allocates
            // Decode the first frame now. If Windows cannot decode the stream (H.264 High 4:4:4, 10 bit, ...) the VP6 plays.
            for (int i = 0; i < 8 && frames.empty() && !videoEnd; ++i) ReadVideo();   // a gap (stream tick) yields no sample
            if (frames.empty()) return false;
            QueryPerformanceFrequency(&qpf);
            worker = std::thread([this]
            {
                try { Decode(); }
                catch (const std::bad_alloc&) { outOfMemory = true; videoEnd = true; audioEnd = true; }   // the film ends instead of the game
            });
            return true;
        }

        // A w * h buffer: a spare one, else a new one. Empty when the memory is not there.
        std::vector<uint32_t> TakeBuffer()
        {
            std::vector<uint32_t> px;
            {
                std::lock_guard l(m);
                if (!spare.empty()) { px = std::move(spare.back()); spare.pop_back(); }
            }
            if (px.empty())
            {
                try { px.resize(size_t(w) * h); }
                catch (const std::bad_alloc&) { px = {}; }
            }
            return px;
        }
        void GiveBack(std::vector<uint32_t>&& px)        // under m
        {
            if (!px.empty()) spare.push_back(std::move(px));
        }

        // Reads one video sample into the queue. Returns false at a decoder error or the stream's end.
        bool ReadVideo()
        {
            DWORD index = 0, flags = 0; LONGLONG pts = 0; ComPtr<IMFSample> s;
            if (FAILED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &index, &flags, &pts, &s)) || (flags & MF_SOURCE_READERF_ERROR))
            {
                videoEnd = true;
                return false;
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { videoEnd = true; return false; }
            if (!s) return true;                        // a gap: no frame this time
            Frame f; f.pts = pts; f.px = TakeBuffer();
            if (f.px.empty())                           // no memory for the frame: stop the film, as at a decoder error
            {
                outOfMemory = true; videoEnd = true; audioEnd = true;
                return false;
            }
            bool copied = false;                        // every pixel written; otherwise the frame is black, as a new buffer was
            auto copy = [&](const BYTE* line, LONG pitch)
            {
                for (UINT32 y = 0; y < h; ++y)
                {
                    const uint32_t* src = reinterpret_cast<const uint32_t*>(line + LONG(y) * pitch);
                    uint32_t* dst = f.px.data() + size_t(y) * w;
                    for (UINT32 x = 0; x < w; ++x) dst[x] = src[x] | 0xFF000000u;   // X8R8G8B8 -> opaque A8R8G8B8
                }
                copied = true;
            };
            ComPtr<IMFMediaBuffer> b;
            if (SUCCEEDED(s->GetBufferByIndex(0, &b)))
            {
                ComPtr<IMF2DBuffer> b2;
                ComPtr<IMFDXGIBuffer> gb;
                BYTE* line = nullptr; LONG pitch = 0; DWORD len = 0;
                bool got = false;
                if (hw && SUCCEEDED(b.As(&gb)))
                {
                    // A texture (array slice) on the separate D3D11 device: copy to the staging texture, map, read.
                    ComPtr<ID3D11Texture2D> tex; UINT slice = 0;
                    if (SUCCEEDED(gb->GetResource(IID_PPV_ARGS(&tex))) && SUCCEEDED(gb->GetSubresourceIndex(&slice)))
                    {
                        D3D11_TEXTURE2D_DESC td; tex->GetDesc(&td);
                        if (!staging)
                        {
                            D3D11_TEXTURE2D_DESC sd = {};
                            sd.Width = w; sd.Height = h; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = td.Format;
                            sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                            dev->CreateTexture2D(&sd, nullptr, &staging);
                        }
                        if (staging)
                        {
                            const D3D11_BOX box = { 0, 0, 0, w, h, 1 };
                            ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex.Get(), slice, &box);
                            D3D11_MAPPED_SUBRESOURCE ms;
                            if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &ms)))
                            {
                                copy(static_cast<const BYTE*>(ms.pData), LONG(ms.RowPitch));
                                ctx->Unmap(staging.Get(), 0);
                                got = true;
                            }
                        }
                    }
                }
                if (!got && SUCCEEDED(b.As(&b2)) && SUCCEEDED(b2->Lock2D(&line, &pitch)))
                {
                    copy(line, pitch);
                    b2->Unlock2D();
                }
                else if (!got && SUCCEEDED(b->Lock(&line, nullptr, &len)))   // a plain buffer: rows by the type's stride
                {
                    // Bottom-up rows: the coded frame's top row is the last one in the buffer, so the start row counts
                    // from the coded height (1088), not from the cropped picture (1080).
                    const LONG st = stride ? stride : LONG(w * 4), as = st < 0 ? -st : st;
                    const UINT32 rows = st < 0 ? codedH : h;
                    if (len >= DWORD(as) * rows) copy(st < 0 ? line + size_t(rows - 1) * as : line, st);
                    b->Unlock();
                }
            }
            b.Reset();
            s.Reset();
            if (!copied) std::fill(f.px.begin(), f.px.end(), 0xFF000000u);
            std::lock_guard l(m);
            frames.push_back(std::move(f));
            return true;
        }

        void Decode()
        {
            while (!stop)
            {
                {   // keep video at most kQueue frames ahead, sound at most ~0.5 s
                    std::unique_lock l(m);
                    const bool videoFull = frames.size() >= kQueue || videoEnd;
                    const bool audioFull = !hasAudio || audioEnd || queued >= 16;
                    if (videoFull && audioFull)
                    {
                        if (videoEnd && (audioEnd || !hasAudio)) return;
                        // Woken when a frame is taken, a sound buffer ends or the film stops; the old 2 ms poll stays as a safety net.
                        wake.wait_for(l, std::chrono::milliseconds(2));
                        continue;
                    }
                }
                size_t pending;
                { std::lock_guard l(m); pending = frames.size(); }
                if (!videoEnd && pending < kQueue) { ReadVideo(); continue; }
                const DWORD stream = MF_SOURCE_READER_FIRST_AUDIO_STREAM;
                DWORD index = 0, flags = 0; LONGLONG pts = 0; ComPtr<IMFSample> s;
                if (FAILED(reader->ReadSample(stream, 0, &index, &flags, &pts, &s))) { audioEnd = true; continue; }
                if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
                {
                    audioEnd = true;
                    continue;
                }
                if (!s) continue;
                {
                    ComPtr<IMFMediaBuffer> cb;
                    if (SUCCEEDED(s->ConvertToContiguousBuffer(&cb)))
                    {
                        BYTE* p = nullptr; DWORD len = 0;
                        if (SUCCEEDED(cb->Lock(&p, nullptr, &len)) && len)
                        {
                            std::vector<BYTE> data;
                            try { data.assign(p, p + len); }
                            catch (const std::bad_alloc&) { cb->Unlock(); throw; }   // nothing left locked; cb and s go with the unwinding
                            cb->Unlock();
                            XAUDIO2_BUFFER xb = {};
                            std::lock_guard l(m);
                            audio.push_back(std::move(data));
                            xb.AudioBytes = len; xb.pAudioData = audio.back().data();
                            ++queued;
                            if (FAILED(voice->SubmitSourceBuffer(&xb))) { audio.pop_back(); --queued; }
                        }
                    }
                }
            }
        }

        double Clock()   // seconds since the start: the sound position, or real time without sound
        {
            if (hasAudio)
            {
                // The sound is the clock while it plays. Afterwards the clock runs on in real time, so frames beyond the
                // sound's end (shorter sound track, decoder rounding) still come due and the film can end.
                if (soundEndClock >= 0.0)
                {
                    LARGE_INTEGER now; QueryPerformanceCounter(&now);
                    return soundEndClock + double(now.QuadPart - soundEndAt.QuadPart) / qpf.QuadPart;
                }
                XAUDIO2_VOICE_STATE st; voice->GetState(&st);
                const double c = double(st.SamplesPlayed) / rate;
                if (audioEnd && st.BuffersQueued == 0) { soundEndClock = c; QueryPerformanceCounter(&soundEndAt); }
                return c;
            }
            LARGE_INTEGER now; QueryPerformanceCounter(&now);
            return double(now.QuadPart - t0.QuadPart) / qpf.QuadPart;
        }

        void Close()
        {
            { std::lock_guard l(m); stop = true; }
            wake.notify_all();
            if (worker.joinable()) worker.join();
            if (voice) { voice->Stop(); voice->FlushSourceBuffers(); voice->DestroyVoice(); voice = nullptr; }
            if (master) { master->DestroyVoice(); master = nullptr; }
            xa.Reset();
            reader.Reset();
            staging.Reset();
            dxgi.Reset();
            ctx.Reset();
            dev.Reset();
            std::lock_guard l(m);
            frames.clear(); audio.clear();
            std::vector<std::vector<uint32_t>>().swap(spare);   // the buffers go now, not when the retired player is deleted
        }
    };

    Player* active = nullptr;                           // the MP4 film and its game player object
    uint8_t* activeGame = nullptr;
    Player* retired = nullptr;                          // ended or stopped; deleted at the next film (the game frees its texture after that)
    bool stopped = false;

    void Retire()
    {
        if (!active) return;
        active->Close();
        delete retired;
        retired = active;
        active = nullptr; activeGame = nullptr;
    }

    std::wstring Mp4Path(const char* name)
    {
        std::filesystem::path p(name);
        p.replace_extension(L".mp4");
        std::error_code ec;
        return std::filesystem::exists(p, ec) ? p.wstring() : std::wstring();
    }

    void MakeTexture(Player& pl)
    {
        // Same as 0x5CEDE0 from 0x5CEE80 on, with the MP4's size and the decoded pixels (no RealGraph shape: [0x8709E4] stays 0).
        pl.texPixels.assign(size_t(pl.w) * pl.h, 0xFF000000u);
        *reinterpret_cast<uintptr_t*>(kHolder) = kTexInfo;
        *reinterpret_cast<uintptr_t*>(kFreeHolder) = kHolder;
        reinterpret_cast<void(__thiscall*)(void*, const char*, void*, int, int, int, int, int, int, int, int)>(kTexBuild)(
            reinterpret_cast<void*>(kHolder), reinterpret_cast<const char*>(kTexName), pl.texPixels.data(), int(pl.w), int(pl.h), 0x20, 0, 0, 0, 0, 0);
        uint8_t* ti = *reinterpret_cast<uint8_t**>(kHolder);
        *reinterpret_cast<int*>(ti + 0x14) = 0x15;      // D3DFMT_A8R8G8B8
        *reinterpret_cast<int*>(ti + 0x08) = 0;
        *reinterpret_cast<int*>(ti + 0x0C) = 0;
        *reinterpret_cast<int*>(ti + 0x10) = 0;
        reinterpret_cast<void(__cdecl*)()>(kRgA)();
        reinterpret_cast<void(__cdecl*)()>(kRgB)();
        reinterpret_cast<void(__thiscall*)(void*)>(kTexCreate)(reinterpret_cast<void*>(kHolder));
        pl.textureMade = true;
    }

    void Upload(Player& pl, const Frame& f)
    {
        IDirect3DTexture9* tex = *reinterpret_cast<IDirect3DTexture9**>(kD3DTex);
        if (!tex) return;
        D3DLOCKED_RECT lr;
        if (FAILED(tex->LockRect(0, &lr, nullptr, 0))) return;
        for (UINT32 y = 0; y < pl.h; ++y)
            memcpy(static_cast<uint8_t*>(lr.pBits) + size_t(y) * lr.Pitch, f.px.data() + size_t(y) * pl.w, size_t(pl.w) * 4);
        tex->UnlockRect(0);
    }

    void OpenAs(uint8_t* gp, Player* pl, const char* name, int arg2, const std::wstring& mp4)
    {
        strncpy_s(reinterpret_cast<char*>(gp + 0x35), 0x100, name, _TRUNCATE);   // as the game (0x43DBD0 into +0x35)
        gp[0x0C] = 0;                        // the MP4 texture has no border
        gp[0x20] = uint8_t(arg2);
        *reinterpret_cast<char**>(gp + 0x24) = reinterpret_cast<char*>(gp + 0x35);
        *reinterpret_cast<void**>(gp + 0x2C) = nullptr;              // no EA AV object
        *reinterpret_cast<void**>(gp + 0x30) = nullptr;
        gp[0x34] = 1;                        // first frame pending
        // Build the texture now, as the game's Open does through its first Update (0x54C02C).
        // FEMovie draws with the holder 0x8385C0 from here on, and the clean up 0x5CD1A0 needs [0x8709E8] even after an early stop.
        MakeTexture(*pl);
        active = pl; activeGame = gp; stopped = false;
        DiagNote("Movies: %s plays as MP4 (%ux%u, %s, decoded on the %s)", std::filesystem::path(mp4).filename().string().c_str(), pl->w, pl->h,
                 pl->hasAudio ? "with sound" : "no sound", pl->hw ? "GPU (D3D11 / DXVA)" : "CPU (no D3D11 video device)");
    }

    void __fastcall OpenHook(uint8_t* gp, void*, const char* name, int arg2, int border)
    {
        if (active) Retire();                           // a film the game never finished (should not happen)
        if (bEnabled && name)
        {
            const std::wstring mp4 = Mp4Path(name);
            if (!mp4.empty())
            {
                // owned here until OpenAs hands it to `active` (plain pointers from there: deleted by Retire, never at exit)
                auto pl = std::make_unique<Player>();
                if (pl->Open(mp4)) { OpenAs(gp, pl.release(), name, arg2, mp4); return; }
                if (pl->hw)                                 // some drivers refuse the GPU path: retry on the CPU
                {
                    pl->Close(); pl.reset();
                    pl = std::make_unique<Player>(); pl->allowHw = false;
                    if (pl->Open(mp4)) { OpenAs(gp, pl.release(), name, arg2, mp4); return; }
                }
                if (pl->outOfMemory)
                    DiagNote("Movies: %s - no memory for its %ux%u frames - the VP6 plays", std::filesystem::path(mp4).filename().string().c_str(), pl->w, pl->h);
                else
                    DiagNote("Movies: %s could not be decoded by Windows (Media Foundation; H.264 must be Baseline / Main / High, 8 bit 4:2:0) - the VP6 plays",
                             std::filesystem::path(mp4).filename().string().c_str());
                pl->Close();
            }
        }
        shOpen.unsafe_thiscall<void>(gp, name, arg2, border);
    }

    bool __fastcall UpdateHook(uint8_t* gp, void*)
    {
        if (!active || gp != activeGame) return shUpdate.unsafe_thiscall<bool>(gp);
        Player& pl = *active;
        if (stopped) { Retire(); return true; }
        if (gp[0x34])
        {
            {   // Wait for the first decoded frame, then start sound and clock together (the texture is black until then).
                std::lock_guard l(pl.m);
                if (pl.frames.empty() && !pl.videoEnd) return false;
            }
            gp[0x34] = 0;
            reinterpret_cast<void(__cdecl*)()>(kStamp)();
            if (pl.hasAudio) { pl.voice->Start(); pl.voiceStarted = true; }
            QueryPerformanceCounter(&pl.t0);
        }
        // Show the newest frame whose time has come.
        const LONGLONG now = LONGLONG(pl.Clock() * 1e7);
        Frame show; bool have = false;
        {
            std::lock_guard l(pl.m);
            while (!pl.frames.empty() && pl.frames.front().pts <= now)
            {
                if (have) pl.GiveBack(std::move(show.px));   // overtaken: its buffer is reused
                show = std::move(pl.frames.front());
                pl.frames.pop_front();
                have = true;
            }
        }
        if (have)
        {
            Upload(pl, show);
            { std::lock_guard l(pl.m); pl.GiveBack(std::move(show.px)); }
            pl.wake.notify_one();                       // room in the queue: the worker decodes on
        }
        bool done;
        {
            std::lock_guard l(pl.m);
            done = pl.videoEnd && pl.frames.empty() && (!pl.hasAudio || pl.soundEndClock >= 0.0);
        }
        if (done)
        {
            if (pl.outOfMemory) DiagNote("Movies: the MP4 stopped at %.2f s - no memory for its %ux%u frames", pl.Clock(), pl.w, pl.h);
            else DiagNote("Movies: the MP4 ended at %.2f s", pl.Clock());
            Retire();                                   // the game now tears down its player and the texture (0x5660F0)
        }
        return done;
    }

    void __cdecl StopHook()
    {
        // Skip / screen change: stop the MP4 reader and voice before the game tears the player down (0x511BC0).
        if (active) { stopped = true; active->Close(); }
        shStop.unsafe_ccall<void>();
        if (active && *reinterpret_cast<uint8_t* const*>(0x8383A4) != activeGame) Retire();   // already torn down; otherwise Update ends it
    }
}

class Movies
{
public:
    Movies()
    {
        WFP::onInitEvent() += []()
        {
            CIniReader iniReader(WSF_INI);
            MV::bEnabled = iniReader.ReadInteger("MOVIES", "MP4Movies", 1) != 0;
            if (*reinterpret_cast<const uint32_t*>(MV::kUV) == 0x2C24548B)                                // mov edx, [esp+0x2C]
                MV::shUV = safetyhook::create_mid(MV::kUV, [](SafetyHookContext& ctx)
                {
                    // MP4 films have no border: [esp+0x10] = vertical extent, [esp+0x14] = 0.
                    const uint8_t* game = *reinterpret_cast<uint8_t* const*>(0x8383A4);
                    if (MV::active && game == MV::activeGame)
                        *reinterpret_cast<float*>(ctx.esp + 0x10) = 1.0f;
                    // VP6 (an HD film pack, too): the film's height over its texture's real height, not over the next
                    // power of two (the same for the game's own films). Only without the border (+0x0C).
                    else if (game && !game[0x0C])
                    {
                        const uint8_t* plat = *reinterpret_cast<uint8_t* const*>(MV::kHolder);
                        auto* tex = plat ? *reinterpret_cast<IDirect3DTexture9* const*>(plat + 0x18) : nullptr;
                        const int16_t h = *reinterpret_cast<const int16_t*>(MV::kHolder + 0x46);
                        D3DSURFACE_DESC d;
                        if (tex && h > 0 && SUCCEEDED(tex->GetLevelDesc(0, &d)) && d.Height)
                            *reinterpret_cast<float*>(ctx.esp + 0x10) = std::min(1.0f, float(h) / float(d.Height));
                    }
                });
            if (!MV::bEnabled) { DiagNote("Movies: VP6 (the game's player; MP4Movies = 0)"); return; }
            const bool ok = *reinterpret_cast<const uint32_t*>(MV::kOpen) == 0x0000A164 &&          // mov eax, fs:[0]
                            *reinterpret_cast<const uint32_t*>(MV::kUpdate) == 0x010CEC81 &&        // sub esp, 0x10C
                            *reinterpret_cast<const uint8_t*>(MV::kStop) == 0xA1 && *reinterpret_cast<const uint32_t*>(MV::kStop + 1) == 0x8383A4 &&
                            *reinterpret_cast<const uint32_t*>(MV::kTexName) == 0x69766F4D;         // "Movi"
            if (!ok || FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE)))
            {
                DiagNote("Movies: MP4 OFF - %s", ok ? "Media Foundation is not available (Windows N edition without the Media Feature Pack?)" : "the movie player is not the game's v1.2 code");
                MV::bEnabled = false;
                return;
            }
            MV::shOpen = safetyhook::create_inline(MV::kOpen, MV::OpenHook);
            MV::shUpdate = safetyhook::create_inline(MV::kUpdate, MV::UpdateHook);
            MV::shStop = safetyhook::create_inline(MV::kStop, MV::StopHook);
            DiagNote("Movies: MP4 on - a film with MOVIES\\<name>.mp4 plays it (Media Foundation + XAudio2), the others the VP6");
        };
    }
} Movies;
