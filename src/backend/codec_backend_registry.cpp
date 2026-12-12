// codec_backend_registry.cpp - Thread-safe optional codec backend registry

#include "audio_io/codec_backend.h"

#include <algorithm>
#include <mutex>

namespace audio_io {

#if defined(_WIN32) && defined(AUDIO_IO_ENABLE_WMF)
namespace backend {
std::shared_ptr<ICodecBackend> createWindowsMediaFoundationBackend();
}
#endif

struct CodecBackendRegistry::Impl {
    mutable std::mutex mutex;
    std::vector<std::shared_ptr<ICodecBackend>> backends;
};

CodecBackendRegistry::CodecBackendRegistry() : impl_(std::make_unique<Impl>()) {
#if defined(_WIN32) && defined(AUDIO_IO_ENABLE_WMF)
    if (auto wmf = backend::createWindowsMediaFoundationBackend()) {
        impl_->backends.push_back(std::move(wmf));
    }
#endif
}

CodecBackendRegistry::~CodecBackendRegistry() = default;

CodecBackendRegistry& CodecBackendRegistry::instance() {
    static CodecBackendRegistry registry;
    return registry;
}

void CodecBackendRegistry::registerBackend(std::shared_ptr<ICodecBackend> backend) {
    if (!backend) return;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::string n = backend->name();
    impl_->backends.erase(
        std::remove_if(impl_->backends.begin(), impl_->backends.end(),
            [&](const std::shared_ptr<ICodecBackend>& b) { return b && b->name() == n; }),
        impl_->backends.end());
    impl_->backends.push_back(std::move(backend));
    std::stable_sort(impl_->backends.begin(), impl_->backends.end(),
        [](const std::shared_ptr<ICodecBackend>& a, const std::shared_ptr<ICodecBackend>& b) {
            return a->priority() < b->priority();
        });
}

void CodecBackendRegistry::unregisterBackend(const std::string& backendName) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->backends.erase(
        std::remove_if(impl_->backends.begin(), impl_->backends.end(),
            [&](const std::shared_ptr<ICodecBackend>& b) {
                return b && b->name() == backendName;
            }),
        impl_->backends.end());
}

std::vector<std::string> CodecBackendRegistry::registeredBackendNames() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    std::vector<std::string> names;
    names.reserve(impl_->backends.size());
    for (const auto& b : impl_->backends) {
        if (b) names.push_back(b->name());
    }
    return names;
}

bool CodecBackendRegistry::hasDecoder(CodecId codec) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (const auto& b : impl_->backends) {
        if (b && b->supportsDecode(codec)) return true;
    }
    return false;
}

bool CodecBackendRegistry::hasEncoder(CodecId codec) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (const auto& b : impl_->backends) {
        if (b && b->supportsEncode(codec)) return true;
    }
    return false;
}

std::unique_ptr<IAudioPacketDecoder> CodecBackendRegistry::createDecoder(CodecId codec) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (const auto& b : impl_->backends) {
        if (b && b->supportsDecode(codec)) {
            if (auto dec = b->createDecoder(codec)) return dec;
        }
    }
    return nullptr;
}

std::unique_ptr<IAudioPacketEncoder> CodecBackendRegistry::createEncoder(CodecId codec) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (const auto& b : impl_->backends) {
        if (b && b->supportsEncode(codec)) {
            if (auto enc = b->createEncoder(codec)) return enc;
        }
    }
    return nullptr;
}

} // namespace audio_io
