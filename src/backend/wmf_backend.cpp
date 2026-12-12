// wmf_backend.cpp - Optional Windows Media Foundation (MFT) packet codec backend
// Part of audio-io
//
// Compiled ONLY on Windows when AUDIO_IO_ENABLE_WMF is enabled in CMake.
// Uses direct packet-level IMFTransform (MFT) decoders/encoders for:
//   - AAC / HE-AAC / HE-AACv2 decoding (CLSID_CMSAACDecMFT)
//   - AAC-LC encoding (CLSID_AACMFTEncoder)
//   - WMA decoding (CLSID_CWMADecMediaObject)
// Never uses black-box IMFSourceReader — all container demuxing (ADTS, MP4/M4A)
// remains 100% owned by audio-io's clean-room container layer.

#include "audio_io/codec_backend.h"

#if defined(_WIN32) && defined(AUDIO_IO_ENABLE_WMF)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace audio_io::backend {
namespace {

using Microsoft::WRL::ComPtr;

// Ensures COM is initialized on the calling thread without disrupting STA UI threads
// (RPC_E_CHANGED_MODE is treated as already-initialized and skips CoUninitialize).
struct ThreadComGuard {
    bool shouldUninit = false;
    ThreadComGuard() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        shouldUninit = SUCCEEDED(hr);
    }
    ~ThreadComGuard() {
        if (shouldUninit) {
            CoUninitialize();
        }
    }
};

class MfRuntimeGuard {
public:
    static bool ensureInitialized() {
        thread_local ThreadComGuard comGuard;
        (void)comGuard;
        static std::once_flag flag;
        static bool ok = false;
        std::call_once(flag, []() {
            const HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
            ok = SUCCEEDED(hr);
        });
        return ok;
    }
};

class WmfAacDecoder final : public IAudioPacketDecoder {
public:
    Expected<bool, AudioError> initialize(const PacketDecoderConfig& config) override {
        if (!MfRuntimeGuard::ensureInitialized()) {
            return makeUnexpected(AudioError{
                "Failed to initialize Windows Media Foundation", 0});
        }

        CLSID clsid = CLSID_CMSAACDecMFT;
        if (config.codec == CodecId::Wma) {
            clsid = CLSID_CWMADecMediaObject;
        } else if (config.codec != CodecId::Aac) {
            return makeUnexpected(AudioError{
                "WMF decoder only handles AAC and WMA codecs", 0});
        }

        HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft_));
        if (FAILED(hr) || !mft_) {
            return makeUnexpected(AudioError{
                "Windows Media Foundation MFT decoder is unavailable on this OS", static_cast<int>(hr)});
        }

        ComPtr<IMFMediaType> inType;
        hr = MFCreateMediaType(&inType);
        if (FAILED(hr)) return makeUnexpected(AudioError{"MFCreateMediaType failed", static_cast<int>(hr)});

        inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        inType->SetGUID(MF_MT_SUBTYPE,
            config.codec == CodecId::Aac ? MFAudioFormat_AAC : MFAudioFormat_WMAudioV8);
        if (config.sampleRateHz > 0) {
            inType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, static_cast<UINT32>(config.sampleRateHz));
        }
        if (config.channelCount > 0) {
            inType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, static_cast<UINT32>(config.channelCount));
        }
        if (config.codec == CodecId::Aac) {
            inType->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0); // Raw AAC payload (stripped of ADTS)
            // Build 12-byte HEAACWAVEINFO header + AudioSpecificConfig
            std::vector<uint8_t> userData(12, 0);
            userData.insert(userData.end(), config.extradata.begin(), config.extradata.end());
            inType->SetBlob(MF_MT_USER_DATA, userData.data(), static_cast<UINT32>(userData.size()));
        } else if (!config.extradata.empty()) {
            inType->SetBlob(MF_MT_USER_DATA, config.extradata.data(),
                            static_cast<UINT32>(config.extradata.size()));
        }

        hr = mft_->SetInputType(0, inType.Get(), 0);
        if (FAILED(hr)) {
            return makeUnexpected(AudioError{
                "WMF MFT rejected input audio media type", static_cast<int>(hr)});
        }

        // Negotiate IEEE Float32 PCM output type.
        bool outputSelected = false;
        for (DWORD idx = 0; ; ++idx) {
            ComPtr<IMFMediaType> outType;
            hr = mft_->GetOutputAvailableType(0, idx, &outType);
            if (hr == MF_E_NO_MORE_TYPES || FAILED(hr)) break;
            GUID sub{};
            if (SUCCEEDED(outType->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFAudioFormat_Float) {
                if (SUCCEEDED(mft_->SetOutputType(0, outType.Get(), 0))) {
                    UINT32 sr = 0, ch = 0;
                    outType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
                    outType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
                    format_.sampleRateHz = static_cast<int>(sr ? sr : config.sampleRateHz);
                    format_.channelCount = static_cast<int>(ch ? ch : config.channelCount);
                    format_.sampleFormat = SampleFormat::Float32;
                    format_.codecId = config.codec;
                    outputSelected = true;
                    break;
                }
            }
        }
        if (!outputSelected) {
            return makeUnexpected(AudioError{
                "WMF MFT could not negotiate Float32 PCM output", 0});
        }

        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        initialized_ = true;
        return true;
    }

    Expected<std::vector<float>, AudioError> decodePacket(std::span<const uint8_t> packet) override {
        if (!initialized_ || !mft_) {
            return makeUnexpected(AudioError{"WMF decoder not initialized", 0});
        }
        if (!packet.empty()) {
            ComPtr<IMFSample> sample;
            ComPtr<IMFMediaBuffer> buf;
            if (FAILED(MFCreateSample(&sample)) ||
                FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(packet.size()), &buf))) {
                return makeUnexpected(AudioError{"Failed to allocate MF sample", 0});
            }
            BYTE* dst = nullptr;
            if (SUCCEEDED(buf->Lock(&dst, nullptr, nullptr))) {
                std::memcpy(dst, packet.data(), packet.size());
                buf->Unlock();
                buf->SetCurrentLength(static_cast<DWORD>(packet.size()));
            }
            sample->AddBuffer(buf.Get());
            const HRESULT hr = mft_->ProcessInput(0, sample.Get(), 0);
            if (FAILED(hr) && hr != MF_E_NOTACCEPTING) {
                return makeUnexpected(AudioError{"WMF ProcessInput failed", static_cast<int>(hr)});
            }
        }
        return drainOutput();
    }

    Expected<std::vector<float>, AudioError> flush() override {
        if (!initialized_ || !mft_) return std::vector<float>{};
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
        return drainOutput();
    }

    void reset() override {
        if (mft_) mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }

    AudioFormat outputFormat() const override { return format_; }

private:
    Expected<std::vector<float>, AudioError> drainOutput() {
        std::vector<float> pcm;
        MFT_OUTPUT_STREAM_INFO info{};
        mft_->GetOutputStreamInfo(0, &info);
        const DWORD bufSize = std::max<DWORD>(info.cbSize, 65536);

        while (true) {
            MFT_OUTPUT_DATA_BUFFER outBuf{};
            ComPtr<IMFSample> outSample;
            ComPtr<IMFMediaBuffer> outMem;
            if ((info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) == 0) {
                MFCreateSample(&outSample);
                MFCreateMemoryBuffer(bufSize, &outMem);
                outSample->AddBuffer(outMem.Get());
                outBuf.pSample = outSample.Get();
            }
            DWORD status = 0;
            const HRESULT hr = mft_->ProcessOutput(0, 1, &outBuf, &status);
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) break;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                for (DWORD idx = 0; ; ++idx) {
                    ComPtr<IMFMediaType> newType;
                    const HRESULT typeHr = mft_->GetOutputAvailableType(0, idx, &newType);
                    if (typeHr == MF_E_NO_MORE_TYPES || FAILED(typeHr)) break;
                    GUID sub{};
                    if (SUCCEEDED(newType->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFAudioFormat_Float) {
                        if (SUCCEEDED(mft_->SetOutputType(0, newType.Get(), 0))) {
                            UINT32 sr = 0, ch = 0;
                            newType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
                            newType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
                            if (sr) format_.sampleRateHz = static_cast<int>(sr);
                            if (ch) format_.channelCount = static_cast<int>(ch);
                            mft_->GetOutputStreamInfo(0, &info);
                            break;
                        }
                    }
                }
                continue;
            }
            if (FAILED(hr)) break;

            if (outBuf.pSample) {
                ComPtr<IMFMediaBuffer> contig;
                if (SUCCEEDED(outBuf.pSample->ConvertToContiguousBuffer(&contig))) {
                    BYTE* ptr = nullptr;
                    DWORD len = 0;
                    if (SUCCEEDED(contig->Lock(&ptr, nullptr, &len)) && len >= sizeof(float)) {
                        const size_t n = len / sizeof(float);
                        const size_t old = pcm.size();
                        pcm.resize(old + n);
                        std::memcpy(pcm.data() + old, ptr, n * sizeof(float));
                        contig->Unlock();
                    }
                }
                if (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) {
                    outBuf.pSample->Release();
                }
            }
        }
        return pcm;
    }

    ComPtr<IMFTransform> mft_;
    AudioFormat format_;
    bool initialized_ = false;
};

class WmfAacEncoder final : public IAudioPacketEncoder {
public:
    Expected<bool, AudioError> initialize(const PacketEncoderConfig& config) override {
        if (!MfRuntimeGuard::ensureInitialized()) {
            return makeUnexpected(AudioError{
                "Failed to initialize Windows Media Foundation", 0});
        }
        if (config.codec != CodecId::Aac) {
            return makeUnexpected(AudioError{
                "WMF encoder currently supports AAC-LC only", 0});
        }

        HRESULT hr = CoCreateInstance(CLSID_AACMFTEncoder, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&mft_));
        if (FAILED(hr) || !mft_) {
            return makeUnexpected(AudioError{
                "Windows Media Foundation AAC encoder MFT unavailable", static_cast<int>(hr)});
        }

        ComPtr<IMFMediaType> outType;
        MFCreateMediaType(&outType);
        outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        outType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        outType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        outType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, static_cast<UINT32>(config.sampleRateHz));
        outType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, static_cast<UINT32>(config.channelCount));
        const UINT32 avgBps = static_cast<UINT32>(std::clamp(config.bitrateKbps, 96, 192) * 1000 / 8);
        outType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, avgBps);
        outType->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
        outType->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);

        hr = mft_->SetOutputType(0, outType.Get(), 0);
        if (FAILED(hr)) {
            return makeUnexpected(AudioError{
                "WMF AAC encoder rejected output type (Windows AAC MFT supports 44100/48000 Hz, 1-2/6 ch)",
                static_cast<int>(hr)});
        }

        ComPtr<IMFMediaType> inType;
        MFCreateMediaType(&inType);
        inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        inType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        inType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        inType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, static_cast<UINT32>(config.sampleRateHz));
        inType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, static_cast<UINT32>(config.channelCount));
        inType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, static_cast<UINT32>(config.channelCount * 2));
        inType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,
                          static_cast<UINT32>(config.sampleRateHz * config.channelCount * 2));

        hr = mft_->SetInputType(0, inType.Get(), 0);
        if (FAILED(hr)) {
            return makeUnexpected(AudioError{
                "WMF AAC encoder rejected PCM16 input type", static_cast<int>(hr)});
        }

        // Retrieve AudioSpecificConfig (skip 12-byte HEAACWAVEINFO prefix).
        ComPtr<IMFMediaType> actualOut;
        if (SUCCEEDED(mft_->GetOutputCurrentType(0, &actualOut))) {
            UINT32 blobLen = 0;
            if (SUCCEEDED(actualOut->GetBlobSize(MF_MT_USER_DATA, &blobLen)) && blobLen > 12) {
                std::vector<uint8_t> blob(blobLen);
                if (SUCCEEDED(actualOut->GetBlob(MF_MT_USER_DATA, blob.data(), blobLen, nullptr))) {
                    extradata_.assign(blob.begin() + 12, blob.end());
                }
            }
        }

        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        initialized_ = true;
        return true;
    }

    Expected<std::vector<std::vector<uint8_t>>, AudioError> encodePcm(
        std::span<const float> interleavedPcm) override {
        if (!initialized_ || !mft_) {
            return makeUnexpected(AudioError{"WMF encoder not initialized", 0});
        }
        if (!interleavedPcm.empty()) {
            const DWORD byteLen = static_cast<DWORD>(interleavedPcm.size() * sizeof(int16_t));
            ComPtr<IMFSample> sample;
            ComPtr<IMFMediaBuffer> buf;
            MFCreateSample(&sample);
            MFCreateMemoryBuffer(byteLen, &buf);
            BYTE* dst = nullptr;
            if (SUCCEEDED(buf->Lock(&dst, nullptr, nullptr))) {
                auto* out16 = reinterpret_cast<int16_t*>(dst);
                for (size_t i = 0; i < interleavedPcm.size(); ++i) {
                    const float clamped = std::clamp(interleavedPcm[i], -1.0f, 1.0f);
                    out16[i] = static_cast<int16_t>(std::lrint(clamped * 32767.0f));
                }
                buf->Unlock();
                buf->SetCurrentLength(byteLen);
            }
            sample->AddBuffer(buf.Get());
            mft_->ProcessInput(0, sample.Get(), 0);
        }
        return drainPackets();
    }

    Expected<std::vector<std::vector<uint8_t>>, AudioError> flush() override {
        if (!initialized_ || !mft_) return std::vector<std::vector<uint8_t>>{};
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
        return drainPackets();
    }

    std::vector<uint8_t> extradata() const override { return extradata_; }
    void reset() override { if (mft_) mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0); }

private:
    Expected<std::vector<std::vector<uint8_t>>, AudioError> drainPackets() {
        std::vector<std::vector<uint8_t>> packets;
        MFT_OUTPUT_STREAM_INFO info{};
        mft_->GetOutputStreamInfo(0, &info);
        const DWORD bufSize = std::max<DWORD>(info.cbSize, 8192);

        while (true) {
            MFT_OUTPUT_DATA_BUFFER outBuf{};
            ComPtr<IMFSample> outSample;
            ComPtr<IMFMediaBuffer> outMem;
            MFCreateSample(&outSample);
            MFCreateMemoryBuffer(bufSize, &outMem);
            outSample->AddBuffer(outMem.Get());
            outBuf.pSample = outSample.Get();

            DWORD status = 0;
            const HRESULT hr = mft_->ProcessOutput(0, 1, &outBuf, &status);
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT || FAILED(hr)) break;

            ComPtr<IMFMediaBuffer> contig;
            if (SUCCEEDED(outSample->ConvertToContiguousBuffer(&contig))) {
                BYTE* ptr = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(contig->Lock(&ptr, nullptr, &len)) && len > 0) {
                    packets.emplace_back(ptr, ptr + len);
                    contig->Unlock();
                }
            }
        }
        return packets;
    }

    ComPtr<IMFTransform> mft_;
    std::vector<uint8_t> extradata_;
    bool initialized_ = false;
};

class WindowsMediaFoundationBackend final : public ICodecBackend {
public:
    std::string name() const override { return "windows-media-foundation"; }
    int priority() const override { return 50; }
    bool supportsDecode(CodecId codec) const override {
        return codec == CodecId::Aac || codec == CodecId::Wma;
    }
    bool supportsEncode(CodecId codec) const override {
        return codec == CodecId::Aac;
    }
    std::unique_ptr<IAudioPacketDecoder> createDecoder(CodecId codec) const override {
        if (!supportsDecode(codec)) return nullptr;
        return std::make_unique<WmfAacDecoder>();
    }
    std::unique_ptr<IAudioPacketEncoder> createEncoder(CodecId codec) const override {
        if (!supportsEncode(codec)) return nullptr;
        return std::make_unique<WmfAacEncoder>();
    }
};

} // namespace

std::shared_ptr<ICodecBackend> createWindowsMediaFoundationBackend() {
    return std::make_shared<WindowsMediaFoundationBackend>();
}

} // namespace audio_io::backend

#endif // _WIN32 && AUDIO_IO_ENABLE_WMF
