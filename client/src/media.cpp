#include "media.hpp"
#include "h264_framing.hpp"
#include "pixel_conversion.hpp"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <codecapi.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <syncstream>
#include <utility>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "wmcodecdspuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

using Microsoft::WRL::ComPtr;
namespace remote::media {
namespace {
void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) { std::ostringstream s; s << what << " (HRESULT 0x" << std::hex << static_cast<unsigned long>(hr) << ')'; throw std::runtime_error(s.str()); }
}
struct Apartment {
    HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Apartment() { if (FAILED(status) && status != RPC_E_CHANGED_MODE) check(status, "CoInitializeEx"); }
    ~Apartment() { if (SUCCEEDED(status)) CoUninitialize(); }
};
struct MfLifetime {
    MfLifetime() { check(MFStartup(MF_VERSION, MFSTARTUP_FULL), "MFStartup"); }
    ~MfLifetime() { MFShutdown(); }
};
ComPtr<IMFMediaType> videoType(const GUID& subtype, const VideoConfig& c) {
    ComPtr<IMFMediaType> t; check(MFCreateMediaType(&t), "MFCreateMediaType");
    check(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "Set major type");
    check(t->SetGUID(MF_MT_SUBTYPE, subtype), "Set video subtype");
    check(MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, c.width, c.height), "Set frame size");
    check(MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, c.fps, 1), "Set frame rate");
    check(MFSetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1), "Set pixel ratio");
    check(t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive), "Set interlace mode");
    return t;
}
void setCodecU32(IMFTransform* transform, const GUID& key, ULONG value) {
    ComPtr<ICodecAPI> codec; if (FAILED(transform->QueryInterface(IID_PPV_ARGS(&codec)))) return;
    VARIANT v; VariantInit(&v); v.vt = VT_UI4; v.ulVal = value; codec->SetValue(&key, &v);
}
void setCodecBool(IMFTransform* transform, const GUID& key, bool value) {
    ComPtr<ICodecAPI> codec; if (FAILED(transform->QueryInterface(IID_PPV_ARGS(&codec)))) return;
    VARIANT v; VariantInit(&v); v.vt = VT_BOOL; v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    codec->SetValue(&key, &v);
}

// Scale and convert on the GPU before readback. This avoids transferring a
// full-resolution BGRA desktop and running scalar RGB/YUV loops per frame.
// Hardware/driver support is optional: callers retain the CPU conversion path.
class GpuNv12Converter {
    ComPtr<ID3D11VideoDevice> videoDevice_;
    ComPtr<ID3D11VideoContext> videoContext_;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    ComPtr<ID3D11VideoProcessor> processor_;
    ComPtr<ID3D11Texture2D> input_, output_, staging_;
    ComPtr<ID3D11VideoProcessorInputView> inputView_;
    ComPtr<ID3D11VideoProcessorOutputView> outputView_;
    uint32_t width_ = 0, height_ = 0;
public:
    bool initialize(ID3D11Device* device, ID3D11DeviceContext* context,
                    const D3D11_TEXTURE2D_DESC& desktop, const VideoConfig& config) noexcept {
        try {
            check(device->QueryInterface(IID_PPV_ARGS(&videoDevice_)), "Get D3D11 video device");
            check(context->QueryInterface(IID_PPV_ARGS(&videoContext_)), "Get D3D11 video context");
            D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
            content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
            content.InputFrameRate = {config.fps, 1}; content.OutputFrameRate = {config.fps, 1};
            content.InputWidth = desktop.Width; content.InputHeight = desktop.Height;
            content.OutputWidth = config.width; content.OutputHeight = config.height;
            content.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
            check(videoDevice_->CreateVideoProcessorEnumerator(&content, &enumerator_), "Create video conversion enumerator");
            UINT support = 0;
            check(enumerator_->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &support), "Check BGRA video conversion");
            if (!(support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT)) return false;
            check(enumerator_->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &support), "Check NV12 video conversion");
            if (!(support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) return false;
            check(videoDevice_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_), "Create video converter");
            auto desc = desktop; desc.Usage = D3D11_USAGE_DEFAULT; desc.CPUAccessFlags = 0;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET; desc.MiscFlags = 0;
            check(device->CreateTexture2D(&desc, nullptr, &input_), "Create video conversion input");
            D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inputView{};
            inputView.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
            check(videoDevice_->CreateVideoProcessorInputView(input_.Get(), enumerator_.Get(), &inputView, &inputView_), "Create video input view");
            desc.Width = config.width; desc.Height = config.height; desc.Format = DXGI_FORMAT_NV12;
            check(device->CreateTexture2D(&desc, nullptr, &output_), "Create NV12 GPU output");
            D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outputView{};
            outputView.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
            check(videoDevice_->CreateVideoProcessorOutputView(output_.Get(), enumerator_.Get(), &outputView, &outputView_), "Create NV12 output view");
            desc.BindFlags = 0; desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            check(device->CreateTexture2D(&desc, nullptr, &staging_), "Create NV12 readback");
            RECT source{0, 0, static_cast<LONG>(desktop.Width), static_cast<LONG>(desktop.Height)};
            RECT destination{0, 0, static_cast<LONG>(config.width), static_cast<LONG>(config.height)};
            videoContext_->VideoProcessorSetStreamFrameFormat(processor_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
            videoContext_->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
            videoContext_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &source);
            videoContext_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &destination);
            videoContext_->VideoProcessorSetOutputTargetRect(processor_.Get(), TRUE, &destination);
            D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb{};
            rgb.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
            videoContext_->VideoProcessorSetStreamColorSpace(processor_.Get(), 0, &rgb);
            D3D11_VIDEO_PROCESSOR_COLOR_SPACE yuv{};
            yuv.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
            videoContext_->VideoProcessorSetOutputColorSpace(processor_.Get(), &yuv);
            width_ = config.width; height_ = config.height; return true;
        } catch (...) { return false; }
    }
    void convert(ID3D11DeviceContext* context, ID3D11Texture2D* captured, std::vector<uint8_t>& nv12) {
        context->CopyResource(input_.Get(), captured);
        D3D11_VIDEO_PROCESSOR_STREAM stream{}; stream.Enable = TRUE; stream.pInputSurface = inputView_.Get();
        check(videoContext_->VideoProcessorBlt(processor_.Get(), outputView_.Get(), 0, 1, &stream), "Convert desktop to NV12 on GPU");
        context->CopyResource(staging_.Get(), output_.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(context->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Read converted NV12 desktop");
        try {
            if (mapped.RowPitch < width_) throw std::runtime_error("Invalid NV12 readback stride");
            nv12.resize(static_cast<size_t>(width_) * height_ * 3 / 2);
            for (uint32_t y = 0; y < height_ + height_ / 2; ++y)
                memcpy(nv12.data() + static_cast<size_t>(y) * width_,
                       static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch, width_);
        } catch (...) { context->Unmap(staging_.Get(), 0); throw; }
        context->Unmap(staging_.Get(), 0);
    }
};
ComPtr<IMFSample> makeSample(const uint8_t* bytes, size_t size, int64_t pts, int64_t duration, DWORD alignment = 0) {
    if (size > MAXDWORD) throw std::runtime_error("Video sample exceeds DWORD size");
    ComPtr<IMFMediaBuffer> b;
    check(MFCreateAlignedMemoryBuffer(static_cast<DWORD>(size), alignment ? alignment - 1 : 0, &b), "Create aligned sample buffer");
    BYTE* dst = nullptr; check(b->Lock(&dst, nullptr, nullptr), "Lock sample buffer");
    memcpy(dst, bytes, size); b->Unlock(); check(b->SetCurrentLength(static_cast<DWORD>(size)), "Set sample length");
    ComPtr<IMFSample> s; check(MFCreateSample(&s), "MFCreateSample"); check(s->AddBuffer(b.Get()), "Add sample buffer");
    check(s->SetSampleTime(pts), "Set sample time"); check(s->SetSampleDuration(duration), "Set sample duration"); return s;
}
ComPtr<IMFSample> outputSample(IMFTransform* t) {
    MFT_OUTPUT_STREAM_INFO info{}; check(t->GetOutputStreamInfo(0, &info), "Get output stream info");
    if (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) return {};
    ComPtr<IMFSample> s; check(MFCreateSample(&s), "Create output sample");
    ComPtr<IMFMediaBuffer> b; check(MFCreateMemoryBuffer(std::max<DWORD>(info.cbSize, 4096), &b), "Create output buffer");
    check(s->AddBuffer(b.Get()), "Add output buffer"); return s;
}
std::vector<uint8_t> sampleBytes(IMFSample* sample) {
    ComPtr<IMFMediaBuffer> b; check(sample->ConvertToContiguousBuffer(&b), "Convert output buffer");
    BYTE* data = nullptr; DWORD size = 0; check(b->Lock(&data, nullptr, &size), "Lock output buffer");
    std::vector<uint8_t> result(data, data + size); b->Unlock(); return result;
}
uint8_t clampByte(int n) { return static_cast<uint8_t>(std::clamp(n, 0, 255)); }
void bgraToNv12(const uint8_t* src, uint32_t stride,
                const std::vector<uint32_t>& sourceX, const std::vector<uint32_t>& sourceY,
                uint32_t width, uint32_t height, std::vector<uint8_t>& nv12) {
    nv12.resize(static_cast<size_t>(width) * height * 3 / 2);
    // Build the nearest-neighbour scale map once per capture session. Computing
    // integer divisions inside both per-pixel loops dominates CPU time at 2K+
    // resolutions, even though the mapping is constant for every captured frame.
    for (uint32_t y = 0; y < height; ++y) {
        const auto* sourceRow = src + static_cast<size_t>(sourceY[y]) * stride;
        auto* destRow = nv12.data() + static_cast<size_t>(y) * width;
        for (uint32_t x = 0; x < width; ++x) {
            const auto* p = sourceRow + static_cast<size_t>(sourceX[x]) * 4;
            destRow[x] = clampByte(((66*p[2] + 129*p[1] + 25*p[0] + 128) >> 8) + 16);
        }
    }
    auto* uv = nv12.data() + static_cast<size_t>(width) * height;
    for (uint32_t y = 0; y < height; y += 2) {
      const auto* row0 = src + static_cast<size_t>(sourceY[y]) * stride;
      const auto* row1 = src + static_cast<size_t>(sourceY[y + 1]) * stride;
      for (uint32_t x = 0; x < width; x += 2) {
        int r = 0, g = 0, b = 0;
        const auto* p00 = row0 + static_cast<size_t>(sourceX[x]) * 4;
        const auto* p01 = row0 + static_cast<size_t>(sourceX[x + 1]) * 4;
        const auto* p10 = row1 + static_cast<size_t>(sourceX[x]) * 4;
        const auto* p11 = row1 + static_cast<size_t>(sourceX[x + 1]) * 4;
        for (const auto* p : {p00, p01, p10, p11}) { r+=p[2]; g+=p[1]; b+=p[0]; }
        r/=4; g/=4; b/=4; const auto index=static_cast<size_t>(y/2)*width+x;
        uv[index]=clampByte(((-38*r - 74*g + 112*b + 128)>>8)+128);
        uv[index+1]=clampByte(((112*r - 94*g - 18*b + 128)>>8)+128);
      }
    }
}
void nv12ToBgra(const uint8_t* src, uint32_t width, uint32_t height, uint32_t stride, std::vector<uint8_t>& bgra) {
    detail::Nv12ToBgra(src, width, height, stride, bgra);
}
void beginTransform(IMFTransform* t) {
    check(t->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "Begin transform streaming");
    check(t->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0), "Start transform stream");
}

// Hardware MFTs are asynchronous. Only call ProcessInput after NeedInput and
// ProcessOutput after HaveOutput; synchronous polling is reserved for software.
class H264Encoder {
    ComPtr<IMFTransform> transform_;
    ComPtr<IMFActivate> activation_;
    ComPtr<IMFMediaEventGenerator> events_;
    VideoConfig config_;
    EncodedFrameCallback callback_;
    const std::atomic<bool>& active_;
    bool hardware_ = false;
    bool streaming_ = false;
    uint32_t inputCredits_ = 0;
    std::string name_;
    std::vector<uint8_t> parameterSets_;
    uint32_t lengthBytes_ = 4;
    bool lengthPrefixed_ = false;
    DWORD inputId_ = 0, outputId_ = 0, inputAlignment_ = 0;
    uint64_t submitted_ = 0, emitted_ = 0;
    std::chrono::steady_clock::time_point lastOutput_;

    static bool annexB(const std::vector<uint8_t>& b) {
        return b.size() >= 4 && b[0] == 0 && b[1] == 0 &&
            (b[2] == 1 || (b[2] == 0 && b[3] == 1));
    }
    static void appendNal(std::vector<uint8_t>& dst, const uint8_t* p, size_t n) {
        dst.insert(dst.end(), {0, 0, 0, 1}); dst.insert(dst.end(), p, p + n);
    }
    void refreshParameterSets() {
        ComPtr<IMFMediaType> type;
        if (FAILED(transform_->GetOutputCurrentType(outputId_, &type))) return;
        UINT32 size = 0;
        if (FAILED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) || !size || size > 65536) return;
        std::vector<uint8_t> header(size);
        if (FAILED(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, header.data(), size, &size))) return;
        if (annexB(header)) { lengthPrefixed_ = false; parameterSets_ = std::move(header); return; }
        // AVCDecoderConfigurationRecord (some vendor MFTs emit AVCC samples).
        if (header.size() < 7 || header[0] != 1) return;
        const uint32_t lengthBytes = (header[4] & 3U) + 1U;
        std::vector<uint8_t> parameters; size_t position = 6;
        auto readNals = [&](unsigned count) {
            for (unsigned i = 0; i < count; ++i) {
                if (position + 2 > header.size()) return false;
                const size_t n = (static_cast<size_t>(header[position]) << 8) | header[position + 1];
                position += 2;
                if (!n || position + n > header.size()) return false;
                appendNal(parameters, header.data() + position, n); position += n;
            }
            return true;
        };
        if (!readNals(header[5] & 31U) || position >= header.size()) return;
        const unsigned pps = header[position++];
        if (readNals(pps)) {
            lengthPrefixed_ = true; lengthBytes_ = lengthBytes; parameterSets_ = std::move(parameters);
        }
    }
    std::vector<uint8_t> normalize(std::vector<uint8_t> bytes) {
        return detail::NormalizeH264AccessUnit(std::move(bytes), lengthPrefixed_, lengthBytes_);
    }
    bool outputOne(bool deliver = true) {
        MFT_OUTPUT_STREAM_INFO info{}; check(transform_->GetOutputStreamInfo(outputId_, &info), "Get H264 output info");
        ComPtr<IMFSample> supplied;
        if (!(info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES)) {
            check(MFCreateSample(&supplied), "Create H264 output sample");
            ComPtr<IMFMediaBuffer> buffer;
            check(MFCreateAlignedMemoryBuffer(std::max<DWORD>(info.cbSize, 4096),
                info.cbAlignment ? info.cbAlignment - 1 : 0, &buffer), "Create aligned H264 output buffer");
            check(supplied->AddBuffer(buffer.Get()), "Add H264 output buffer");
        }
        MFT_OUTPUT_DATA_BUFFER output{}; output.dwStreamID = outputId_; output.pSample = supplied.Get(); DWORD status = 0;
        const HRESULT hr = transform_->ProcessOutput(0, 1, &output, &status);
        ComPtr<IMFCollection> outputEvents; outputEvents.Attach(output.pEvents);
        ComPtr<IMFSample> sample;
        if (output.pSample == supplied.Get()) sample = supplied;
        else sample.Attach(output.pSample);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return false;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            auto out = videoType(MFVideoFormat_H264, config_);
            out->SetUINT32(MF_MT_AVG_BITRATE, config_.bitrateBps);
            out->SetUINT32(MF_MT_MPEG2_PROFILE, 66);
            check(transform_->SetOutputType(outputId_, out.Get(), 0), "Reset H264 output type");
            refreshParameterSets(); return false;
        }
        check(hr, "Encode H264 frame");
        if (!sample || (output.dwStatus & MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) == MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) return false;
        // During shutdown the transform must still receive ProcessOutput for
        // every HaveOutput event, but session callbacks must never be invoked.
        if (!deliver) return true;
        if (!emitted_) refreshParameterSets();
        EncodedVideoFrame frame; frame.annexB = normalize(sampleBytes(sample.Get()));
        sample->GetSampleTime(&frame.pts100ns);
        UINT32 clean = 0; sample->GetUINT32(MFSampleExtension_CleanPoint, &clean);
        frame.keyframe = clean != 0;
        bool hasSps = false;
        for (size_t i = 0; i + 3 < frame.annexB.size(); ++i) {
            if (frame.annexB[i] == 0 && frame.annexB[i+1] == 0 && frame.annexB[i+2] == 1) {
                const auto nal = frame.annexB[i+3] & 31U;
                frame.keyframe = frame.keyframe || nal == 5; hasSps = hasSps || nal == 7;
            }
        }
        if (frame.keyframe && !hasSps) {
            refreshParameterSets();
            if (!parameterSets_.empty()) frame.annexB.insert(frame.annexB.begin(), parameterSets_.begin(), parameterSets_.end());
        }
        if (!frame.annexB.empty()) {
            ++emitted_; lastOutput_ = std::chrono::steady_clock::now(); callback_(std::move(frame));
        }
        return true;
    }
public:
    H264Encoder(VideoConfig c, EncodedFrameCallback cb, const std::atomic<bool>& active)
        : config_(std::move(c)), callback_(std::move(cb)), active_(active) {}
    ~H264Encoder() {
        if (transform_) {
            if (streaming_) {
                transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, inputId_);
                const auto drainResult = transform_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
                bool drained = false;
                if (SUCCEEDED(drainResult)) {
                    try {
                        if (events_) {
                            // Async MFT drain completion is an event, not the
                            // return from COMMAND_DRAIN. Keep all COM references
                            // alive until the transform has released its work.
                            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                            while (!drained && std::chrono::steady_clock::now() < deadline) {
                                ComPtr<IMFMediaEvent> event;
                                const auto hr = events_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event);
                                if (hr == MF_E_NO_EVENTS_AVAILABLE) {
                                    std::this_thread::sleep_for(std::chrono::milliseconds(1)); continue;
                                }
                                check(hr, "Poll encoder drain event");
                                HRESULT eventStatus = S_OK; check(event->GetStatus(&eventStatus), "Get drain event status");
                                check(eventStatus, "Encoder drain event");
                                MediaEventType type{}; check(event->GetType(&type), "Get drain event type");
                                if (type == METransformHaveOutput) outputOne(false);
                                else if (type == METransformDrainComplete) drained = true;
                                else if (type == MEError) break;
                                // Ignore old NeedInput credits: EOS disallows
                                // any further ProcessInput, even while active_.
                            }
                        } else {
                            for (unsigned i = 0; i < 128 && outputOne(false); ++i) {}
                            drained = true;
                        }
                    } catch (const std::exception& error) {
                        std::osyncstream(std::cerr) << "LOG: encoder drain failed: " << error.what() << '\n';
                    } catch (...) {}
                }
                if (events_) {
                    std::osyncstream(std::cerr) << (drained
                        ? "LOG: asynchronous H264 encoder drain complete\n"
                        : "LOG: asynchronous H264 encoder drain incomplete; shutting down explicitly\n");
                }
                transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
            }
            // An async MFT owns RTWorkQ jobs and its event queue. Releasing COM
            // pointers / unloading the vendor DLL is not a shutdown barrier.
            // IMFShutdown must complete while transform and event refs remain
            // alive, before IMFActivate releases its cached object.
            ComPtr<IMFShutdown> shutdown;
            if (SUCCEEDED(transform_.As(&shutdown))) {
                const auto hr = shutdown->Shutdown();
                MFSHUTDOWN_STATUS status = MFSHUTDOWN_INITIATED;
                const auto statusHr = shutdown->GetShutdownStatus(&status);
                if (events_) {
                    std::osyncstream(std::cerr) << "LOG: asynchronous H264 encoder shutdown hr="
                        << std::hex << static_cast<unsigned long>(hr) << " status_hr="
                        << static_cast<unsigned long>(statusHr) << std::dec
                        << " completed=" << (SUCCEEDED(statusHr) && status == MFSHUTDOWN_COMPLETED) << '\n';
                }
            }
        }
        if (activation_) activation_->ShutdownObject();
        events_.Reset(); transform_.Reset(); activation_.Reset();
    }
    void configure(IMFTransform* transform, IMFActivate* activation, std::string name, bool hardware) {
        transform_ = transform; activation_ = activation; hardware_ = hardware; name_ = std::move(name);
        ComPtr<IMFAttributes> attributes; check(transform_->GetAttributes(&attributes), "Get encoder attributes");
        UINT32 async = 0; attributes->GetUINT32(MF_TRANSFORM_ASYNC, &async);
        if (hardware_ && !async) throw std::runtime_error("Hardware encoder does not expose asynchronous MFT events");
        if (async) {
            check(attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE), "Unlock asynchronous H264 MFT");
            check(transform_.As(&events_), "Get H264 MFT event generator");
        }
        DWORD inputs = 0, outputs = 0;
        check(transform_->GetStreamCount(&inputs, &outputs), "Get encoder stream count");
        if (inputs != 1 || outputs != 1) throw std::runtime_error("H264 encoder must have one input and one output stream");
        const auto ids = transform_->GetStreamIDs(1, &inputId_, 1, &outputId_);
        if (ids == E_NOTIMPL) { inputId_ = 0; outputId_ = 0; }
        else check(ids, "Get encoder stream IDs");
        attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
        setCodecBool(transform_.Get(), CODECAPI_AVLowLatencyMode, true);
        setCodecU32(transform_.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        setCodecU32(transform_.Get(), CODECAPI_AVEncMPVGOPSize, config_.fps);
        setCodecU32(transform_.Get(), CODECAPI_AVEncCommonMeanBitRate, config_.bitrateBps);
        auto out = videoType(MFVideoFormat_H264, config_);
        out->SetUINT32(MF_MT_AVG_BITRATE, config_.bitrateBps); out->SetUINT32(MF_MT_MPEG2_PROFILE, 66);
        auto in = videoType(MFVideoFormat_NV12, config_);
        in->SetUINT32(MF_MT_DEFAULT_STRIDE, config_.width);
        in->SetUINT32(MF_MT_SAMPLE_SIZE, config_.width * config_.height * 3 / 2);
        // Standard encoder order is output then input; several vendor MFTs
        // require input first, so retry with types cleared.
        HRESULT output = transform_->SetOutputType(outputId_, out.Get(), 0);
        HRESULT input = SUCCEEDED(output) ? transform_->SetInputType(inputId_, in.Get(), 0) : output;
        if (FAILED(input)) {
            transform_->SetInputType(inputId_, nullptr, 0); transform_->SetOutputType(outputId_, nullptr, 0);
            check(transform_->SetInputType(inputId_, in.Get(), 0), "Set encoder NV12 input type");
            check(transform_->SetOutputType(outputId_, out.Get(), 0), "Set encoder H264 output type");
        }
        MFT_INPUT_STREAM_INFO inputInfo{};
        check(transform_->GetInputStreamInfo(inputId_, &inputInfo), "Get encoder input buffer requirements");
        inputAlignment_ = inputInfo.cbAlignment;
        setCodecBool(transform_.Get(), CODECAPI_AVLowLatencyMode, true);
        setCodecU32(transform_.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        setCodecU32(transform_.Get(), CODECAPI_AVEncMPVGOPSize, config_.fps);
        setCodecU32(transform_.Get(), CODECAPI_AVEncCommonMeanBitRate, config_.bitrateBps);
        refreshParameterSets();
        check(transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "Begin encoder streaming");
        streaming_ = true;
        check(transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0), "Start encoder stream");
        lastOutput_ = std::chrono::steady_clock::now();
        if (events_) {
            const auto deadline = lastOutput_ + std::chrono::seconds(1);
            while (active_ && !inputCredits_) {
                pump();
                if (std::chrono::steady_clock::now() > deadline) throw std::runtime_error("Hardware encoder did not request NV12 input within 1 second");
                if (!inputCredits_) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
    }
    void pump() {
        if (!events_) { for (unsigned n = 0; n < 64 && outputOne(); ++n) {} return; }
        for (unsigned i = 0; i < 128; ++i) {
            ComPtr<IMFMediaEvent> event;
            const auto hr = events_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event);
            if (hr == MF_E_NO_EVENTS_AVAILABLE) break;
            check(hr, "Poll asynchronous encoder event");
            HRESULT eventStatus = S_OK; check(event->GetStatus(&eventStatus), "Get encoder event status");
            check(eventStatus, "Asynchronous encoder event");
            MediaEventType type{}; check(event->GetType(&type), "Get encoder event type");
            if (type == METransformNeedInput) inputCredits_ = std::min(inputCredits_ + 1, 32U);
            else if (type == METransformHaveOutput) outputOne();
            else if (type == MEError) throw std::runtime_error("Hardware encoder reported MEError");
        }
        if (submitted_ > emitted_ && std::chrono::steady_clock::now() - lastOutput_ > std::chrono::milliseconds(1500))
            throw std::runtime_error("Hardware H264 encoder stalled without output for 1500 ms");
    }
    void submit(IMFSample* sample, bool keyframe) {
        if (events_) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            while (active_ && !inputCredits_) {
                pump();
                if (std::chrono::steady_clock::now() > deadline) throw std::runtime_error("Hardware H264 encoder input stalled for 500 ms");
                if (!inputCredits_) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (!active_) return;
        }
        if (keyframe) setCodecU32(transform_.Get(), CODECAPI_AVEncVideoForceKeyFrame, 1);
        HRESULT hr = transform_->ProcessInput(inputId_, sample, 0);
        if (!events_ && hr == MF_E_NOTACCEPTING) { pump(); hr = transform_->ProcessInput(inputId_, sample, 0); }
        check(hr, "Submit encoder NV12 frame");
        if (events_) --inputCredits_;
        if (!submitted_) lastOutput_ = std::chrono::steady_clock::now();
        ++submitted_; pump();
    }
    const std::string& name() const { return name_; }
    bool hardware() const { return hardware_; }
    DWORD inputAlignment() const { return inputAlignment_; }
};

std::string utf8(const wchar_t* value) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "H264 hardware MFT";
    std::string result(n, '\0'); WideCharToMultiByte(CP_UTF8, 0, value, -1, result.data(), n, nullptr, nullptr);
    result.pop_back(); return result;
}
std::unique_ptr<H264Encoder> createEncoder(const VideoConfig& config, const EncodedFrameCallback& callback,
    const std::atomic<bool>& active, bool hardware, std::string& diagnostics) {
    if (!hardware) {
        ComPtr<IMFTransform> transform;
        check(CoCreateInstance(CLSID_CMSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&transform)), "Create software H264 encoder");
        auto encoder = std::make_unique<H264Encoder>(config, callback, active);
        encoder->configure(transform.Get(), nullptr, "Software: Microsoft H264 Encoder", false); return encoder;
    }
    MFT_REGISTER_TYPE_INFO input{MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO output{MFMediaType_Video, MFVideoFormat_H264};
    IMFActivate** raw = nullptr; UINT32 count = 0;
    const auto hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
        &input, &output, &raw, &count);
    if (FAILED(hr)) { diagnostics = "Hardware H264 enumeration failed"; return {}; }
    std::vector<ComPtr<IMFActivate>> candidates(count);
    for (UINT32 i = 0; i < count; ++i) candidates[i].Attach(raw[i]);
    CoTaskMemFree(raw);
    if (!count) { diagnostics = "No hardware NV12/H264 MFT is installed"; return {}; }
    for (UINT32 i = 0; i < count && active; ++i) {
        try {
            auto encoder = std::make_unique<H264Encoder>(config, callback, active);
            ComPtr<IMFTransform> transform;
            check(candidates[i]->ActivateObject(IID_PPV_ARGS(&transform)), "Activate hardware H264 encoder");
            WCHAR* name = nullptr; UINT32 length = 0;
            std::string label = "H264 hardware MFT";
            if (SUCCEEDED(candidates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &length))) {
                label = utf8(name); CoTaskMemFree(name);
            }
            encoder->configure(transform.Get(), candidates[i].Get(), "Hardware: " + label, true);
            return encoder;
        } catch (const std::exception& error) {
            if (!diagnostics.empty()) diagnostics += "; "; diagnostics += error.what();
            candidates[i]->ShutdownObject();
        }
    }
    return {};
}
}

struct DesktopH264Capture::Impl {
    std::atomic<bool> active{false}, forceKeyframe{false}; std::thread worker;
    std::atomic<uint32_t> frameRateLimit{0};
    std::atomic<double> captureConvertMs{0}, encodeSubmitMs{0};
    std::atomic<bool> gpuConversion{false};
    mutable std::mutex errorMutex;
    std::string lastError;
    std::string encoderName, fallbackReason;
    void setError(std::string message) { std::lock_guard lock(errorMutex); lastError = std::move(message); }
    void setEncoderStatus(std::string name, std::string fallback) {
        std::lock_guard lock(errorMutex); encoderName = std::move(name); fallbackReason = std::move(fallback);
    }
    void run(VideoConfig c, EncodedFrameCallback callback, std::promise<std::string> ready) {
        bool announced=false;
        try {
            Apartment apartment; MfLifetime mf;
            ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context; D3D_FEATURE_LEVEL feature{};
            check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&device,&feature,&context),"D3D11CreateDevice");
            ComPtr<IDXGIDevice> dxgi; check(device.As(&dxgi),"Query DXGI device"); ComPtr<IDXGIAdapter> adapter; check(dxgi->GetAdapter(&adapter),"Get DXGI adapter");
            ComPtr<IDXGIOutput> output; check(adapter->EnumOutputs(c.outputIndex,&output),"Select display output"); ComPtr<IDXGIOutput1> output1; check(output.As(&output1),"Query Desktop Duplication output");
            ComPtr<IDXGIOutputDuplication> duplication; check(output1->DuplicateOutput(device.Get(),&duplication),"DuplicateOutput");
            DXGI_OUTDUPL_DESC desktop{}; duplication->GetDesc(&desktop);
            if(desktop.Rotation != DXGI_MODE_ROTATION_IDENTITY && desktop.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED) throw std::runtime_error("Rotated monitors are not yet supported");
            D3D11_TEXTURE2D_DESC texture{}; texture.Width=desktop.ModeDesc.Width; texture.Height=desktop.ModeDesc.Height; texture.MipLevels=1; texture.ArraySize=1; texture.Format=DXGI_FORMAT_B8G8R8A8_UNORM; texture.SampleDesc.Count=1; texture.Usage=D3D11_USAGE_STAGING; texture.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> staging; check(device->CreateTexture2D(&texture,nullptr,&staging),"Create capture staging texture");
            GpuNv12Converter gpuConverter;
            gpuConversion = gpuConverter.initialize(device.Get(), context.Get(), texture, c);
            std::vector<uint32_t> sourceX(c.width), sourceY(c.height);
            for (uint32_t x = 0; x < c.width; ++x) sourceX[x] = static_cast<uint32_t>(static_cast<uint64_t>(x) * texture.Width / c.width);
            for (uint32_t y = 0; y < c.height; ++y) sourceY[y] = static_cast<uint32_t>(static_cast<uint64_t>(y) * texture.Height / c.height);
            std::string fallback;
            std::unique_ptr<H264Encoder> encoder;
            if (c.encoderMode != "software") encoder = createEncoder(c, callback, active, true, fallback);
            if (!encoder) {
                if (c.encoderMode == "hardware") throw std::runtime_error("Hardware encoder unavailable: " + fallback);
                encoder = createEncoder(c, callback, active, false, fallback);
            }
            setEncoderStatus(encoder->name(), fallback);
            ready.set_value({}); announced=true; std::vector<uint8_t> nv12;
            const auto origin=std::chrono::steady_clock::now(); auto next=origin;
            while(active.load()) {
                const auto limit = frameRateLimit.load(std::memory_order_relaxed);
                const auto effectiveFps = limit ? std::min(c.fps, limit) : c.fps;
                const auto interval = std::chrono::nanoseconds(1'000'000'000ULL / effectiveFps);
                const auto sampleDuration = 10'000'000 / effectiveFps;
                std::this_thread::sleep_until(next); next+=interval; const auto now=std::chrono::steady_clock::now(); if(next<now) next=now+interval;
                const auto captureBegin = std::chrono::steady_clock::now();
                DXGI_OUTDUPL_FRAME_INFO info{}; ComPtr<IDXGIResource> resource; const HRESULT hr=duplication->AcquireNextFrame(0,&info,&resource);
                if(hr==DXGI_ERROR_WAIT_TIMEOUT) { if(nv12.empty()) continue; }
                else {
                    check(hr,"Acquire desktop frame (reconnect session after display mode changes)");
                    try { ComPtr<ID3D11Texture2D> captured; check(resource.As(&captured),"Get capture texture");
                        if (gpuConversion) {
                            try { gpuConverter.convert(context.Get(), captured.Get(), nv12); }
                            catch (...) { gpuConversion = false; }
                        }
                        if (!gpuConversion) {
                            context->CopyResource(staging.Get(),captured.Get()); D3D11_MAPPED_SUBRESOURCE mapped{}; check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped),"Map captured desktop");
                            try { bgraToNv12(static_cast<const uint8_t*>(mapped.pData),mapped.RowPitch,sourceX,sourceY,c.width,c.height,nv12); } catch(...) {context->Unmap(staging.Get(),0);throw;} context->Unmap(staging.Get(),0);
                        }
                    } catch(...) {duplication->ReleaseFrame();throw;} duplication->ReleaseFrame();
                }
                captureConvertMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - captureBegin).count();
                const bool keyframe = forceKeyframe.exchange(false);
                const auto pts=std::chrono::duration_cast<std::chrono::nanoseconds>(now-origin).count()/100; auto sample=makeSample(nv12.data(),nv12.size(),pts,sampleDuration,encoder->inputAlignment());
                const auto submitBegin = std::chrono::steady_clock::now();
                try { encoder->submit(sample.Get(), keyframe); }
                catch (const std::exception& error) {
                    if (!active || !encoder->hardware() || c.encoderMode != "auto") throw;
                    fallback = "Hardware runtime failure: " + std::string(error.what());
                    encoder.reset();
                    encoder = createEncoder(c, callback, active, false, fallback);
                    setEncoderStatus(encoder->name(), fallback);
                    // A fresh encoder starts a new prediction chain. Force an
                    // IDR with SPS/PPS before sending any software P pictures.
                    sample = makeSample(nv12.data(),nv12.size(),pts,sampleDuration,encoder->inputAlignment());
                    sample->SetUINT32(MFSampleExtension_Discontinuity, TRUE);
                    encoder->submit(sample.Get(), true);
                }
                encodeSubmitMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - submitBegin).count();
            }
        } catch(const std::exception& e) { setError(e.what()); if(!announced) ready.set_value(e.what()); else OutputDebugStringA(e.what()); }
        catch(...) { setError("Unknown capture worker error"); if(!announced) ready.set_value("Unknown capture worker error"); }
        active=false;
    }
};
DesktopH264Capture::DesktopH264Capture():impl_(std::make_unique<Impl>()){}
DesktopH264Capture::~DesktopH264Capture(){Stop();}
bool DesktopH264Capture::Start(VideoConfig c, EncodedFrameCallback cb, std::string* error){
    Stop();
    // Durations are session-local even if validation or hardware startup fails.
    impl_->captureConvertMs = 0; impl_->encodeSubmitMs = 0; impl_->gpuConversion = false;
    impl_->frameRateLimit = 0;
    impl_->setError({}); impl_->setEncoderStatus({}, {}); impl_->forceKeyframe=false; if(!cb || c.width<16 || c.height<16 || c.width>7680 || c.height>4320 || (c.width&1) || (c.height&1) || c.fps<1 || c.fps>240 || c.bitrateBps<100000 || (c.encoderMode != "auto" && c.encoderMode != "software" && c.encoderMode != "hardware")){impl_->setError("Invalid even-sized video configuration, encoder mode, or callback");if(error)*error=LastError();return false;}
    impl_->active=true; std::promise<std::string> p; auto future=p.get_future(); impl_->worker=std::thread(&Impl::run,impl_.get(),c,std::move(cb),std::move(p)); const auto message=future.get(); if(!message.empty()){if(error)*error=message;Stop();return false;} return true;
}
void DesktopH264Capture::Stop(){impl_->active=false;if(impl_->worker.joinable())impl_->worker.join();}
void DesktopH264Capture::RequestKeyframe(){impl_->forceKeyframe=true;}
void DesktopH264Capture::SetFrameRateLimit(uint32_t fps) noexcept {
    impl_->frameRateLimit.store(std::min(fps, 240U), std::memory_order_relaxed);
}
bool DesktopH264Capture::running()const noexcept{return impl_->active.load();}
std::string DesktopH264Capture::LastError()const{std::lock_guard lock(impl_->errorMutex);return impl_->lastError;}
std::string DesktopH264Capture::EncoderName()const{std::lock_guard lock(impl_->errorMutex);return impl_->encoderName;}
std::string DesktopH264Capture::EncoderFallbackReason()const{std::lock_guard lock(impl_->errorMutex);return impl_->fallbackReason;}
CapturePerformanceStats DesktopH264Capture::PerformanceStats() const noexcept {
    return {impl_->captureConvertMs.load(), impl_->encodeSubmitMs.load(), impl_->gpuConversion.load()};
}

struct H264VideoDecoder::Impl {
    std::mutex mutex; ComPtr<IMFTransform> decoder; DecodedFrameCallback callback; VideoConfig config; bool mfStarted=false;
    void chooseOutput(){
        for(DWORD index=0;;++index){ComPtr<IMFMediaType> type; const HRESULT hr=decoder->GetOutputAvailableType(0,index,&type); if(hr==MF_E_NO_MORE_TYPES)break;check(hr,"Get decoder output type");GUID subtype{};type->GetGUID(MF_MT_SUBTYPE,&subtype);if(subtype!=MFVideoFormat_NV12)continue;
            check(decoder->SetOutputType(0,type.Get(),0),"Set decoder NV12 output");return;}
        throw std::runtime_error("MF H264 decoder exposes no NV12 output");
    }
    void drain(){
        for(;;){auto sample=outputSample(decoder.Get());MFT_OUTPUT_DATA_BUFFER b{};b.pSample=sample.Get();DWORD status=0;HRESULT hr=decoder->ProcessOutput(0,1,&b,&status);if(b.pEvents)b.pEvents->Release();
            if(hr==MF_E_TRANSFORM_NEED_MORE_INPUT)break;if(hr==MF_E_TRANSFORM_STREAM_CHANGE){chooseOutput();continue;}check(hr,"Decode H264 access unit");if(!sample&&b.pSample)sample.Attach(b.pSample);if(!sample)break;
            auto bytes=sampleBytes(sample.Get());ComPtr<IMFMediaType> type;check(decoder->GetOutputCurrentType(0,&type),"Get current decoded type");UINT32 width=0,height=0;check(MFGetAttributeSize(type.Get(),MF_MT_FRAME_SIZE,&width,&height),"Get decoded dimensions");
            UINT32 stride=width;type->GetUINT32(MF_MT_DEFAULT_STRIDE,&stride);if(stride<width || stride>32768 || width>7680 || height>4320 || bytes.size()<static_cast<size_t>(stride)*height*3/2)throw std::runtime_error("Invalid decoded NV12 buffer dimensions");
            DecodedVideoFrame frame;frame.width=width;frame.height=height;sample->GetSampleTime(&frame.pts100ns);nv12ToBgra(bytes.data(),width,height,stride,frame.bgra);
            MFVideoArea aperture{};UINT32 apertureSize=0;HRESULT apertureHr=type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,reinterpret_cast<UINT8*>(&aperture),sizeof(aperture),&apertureSize);
            if(FAILED(apertureHr)) apertureHr=type->GetBlob(MF_MT_GEOMETRIC_APERTURE,reinterpret_cast<UINT8*>(&aperture),sizeof(aperture),&apertureSize);
            const uint32_t x=SUCCEEDED(apertureHr)?std::max<int>(0,aperture.OffsetX.value):0;const uint32_t y=SUCCEEDED(apertureHr)?std::max<int>(0,aperture.OffsetY.value):0;
            const uint32_t visibleWidth=SUCCEEDED(apertureHr)&&aperture.Area.cx>0?static_cast<uint32_t>(aperture.Area.cx):std::min(config.width,width);
            const uint32_t visibleHeight=SUCCEEDED(apertureHr)&&aperture.Area.cy>0?static_cast<uint32_t>(aperture.Area.cy):std::min(config.height,height);
            if(visibleWidth>0 && visibleHeight>0 && x+visibleWidth<=width && y+visibleHeight<=height && (visibleWidth!=width||visibleHeight!=height||x||y)){
                std::vector<uint8_t> cropped(static_cast<size_t>(visibleWidth)*visibleHeight*4);for(uint32_t row=0;row<visibleHeight;++row)memcpy(cropped.data()+static_cast<size_t>(row)*visibleWidth*4,frame.bgra.data()+(static_cast<size_t>(row+y)*width+x)*4,static_cast<size_t>(visibleWidth)*4);frame.bgra=std::move(cropped);frame.width=visibleWidth;frame.height=visibleHeight;
            }
            callback(std::move(frame));
        }
    }
};
H264VideoDecoder::H264VideoDecoder():impl_(std::make_unique<Impl>()){}
H264VideoDecoder::~H264VideoDecoder(){Close();}
bool H264VideoDecoder::Open(VideoConfig c,DecodedFrameCallback callback,std::string* error){
    Close();try{Apartment apartment;check(MFStartup(MF_VERSION,MFSTARTUP_FULL),"MFStartup decoder");impl_->mfStarted=true;impl_->config=c;impl_->callback=std::move(callback);if(!impl_->callback)throw std::runtime_error("Missing decoded frame callback");
        check(CoCreateInstance(CLSID_CMSH264DecoderMFT,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&impl_->decoder)),"Create MF H264 decoder");ComPtr<IMFAttributes> attributes;if(SUCCEEDED(impl_->decoder->GetAttributes(&attributes)))attributes->SetUINT32(MF_LOW_LATENCY,TRUE);
        // Microsoft H264 decoder uses VT_UI4 for this codec property. It
        // otherwise retains samples for display reordering even with no B frames.
        setCodecU32(impl_->decoder.Get(), CODECAPI_AVLowLatencyMode, TRUE);
        auto type=videoType(MFVideoFormat_H264,c);check(impl_->decoder->SetInputType(0,type.Get(),0),"Set decoder H264 input");impl_->chooseOutput();beginTransform(impl_->decoder.Get());return true;
    }catch(const std::exception&e){if(error)*error=e.what();Close();return false;}
}
bool H264VideoDecoder::PushAccessUnit(const uint8_t* data,size_t size,int64_t pts,std::string* error){
    std::lock_guard lock(impl_->mutex);try{Apartment apartment;if(!impl_->decoder)throw std::runtime_error("Decoder is closed");if(!data||size==0||size>16*1024*1024)throw std::runtime_error("Invalid H264 access unit size");auto sample=makeSample(data,size,pts,10'000'000/std::max(1U,impl_->config.fps));
        HRESULT hr=impl_->decoder->ProcessInput(0,sample.Get(),0);if(hr==MF_E_NOTACCEPTING){impl_->drain();hr=impl_->decoder->ProcessInput(0,sample.Get(),0);}check(hr,"Submit H264 access unit");impl_->drain();return true;
    }catch(const std::exception&e){if(error)*error=e.what();return false;}
}
void H264VideoDecoder::Close(){std::lock_guard lock(impl_->mutex);impl_->decoder.Reset();impl_->callback={};if(impl_->mfStarted){MFShutdown();impl_->mfStarted=false;}}
} // namespace remote::media
