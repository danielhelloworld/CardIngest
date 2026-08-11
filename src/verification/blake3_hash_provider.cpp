#include "cardingest/verification/blake3_hash_provider.hpp"

#include <blake3.h>

#include <array>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace cardingest {
namespace {

class Blake3IncrementalHasher final : public IHashProvider::IncrementalHasher {
public:
    Blake3IncrementalHasher() { blake3_hasher_init(&hasher_); }

    void update(const std::span<const std::uint8_t> data) override {
        if (finalized_) throw std::logic_error("BLAKE3 hasher is already finalized");
        blake3_hasher_update(&hasher_, data.data(), data.size());
    }

    std::string finalize() override {
        if (finalized_) throw std::logic_error("BLAKE3 hasher is already finalized");
        finalized_ = true;
        std::array<std::uint8_t, BLAKE3_OUT_LEN> output{};
        blake3_hasher_finalize(&hasher_, output.data(), output.size());
        std::ostringstream encoded;
        encoded << std::hex << std::setfill('0');
        for (const auto byte : output) encoded << std::setw(2) << static_cast<unsigned>(byte);
        return encoded.str();
    }

private:
    blake3_hasher hasher_{};
    bool finalized_{false};
};

} // namespace

Blake3HashProvider::Blake3HashProvider(const std::size_t bufferSize) : bufferSize_(bufferSize) {
    if (bufferSize_ == 0) throw std::invalid_argument("Hash buffer size must be non-zero");
}

std::string Blake3HashProvider::algorithm() const {
    return "BLAKE3-256";
}

std::unique_ptr<IHashProvider::IncrementalHasher> Blake3HashProvider::createIncremental() const {
    return std::make_unique<Blake3IncrementalHasher>();
}

std::string Blake3HashProvider::hashFile(
    const std::filesystem::path& path,
    const std::stop_token stopToken) const {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("Unable to open file for hashing");

    auto hasher = createIncremental();
    std::vector<char> buffer(bufferSize_);
    while (stream) {
        if (stopToken.stop_requested()) throw std::runtime_error("Hashing cancelled");
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = stream.gcount();
        if (count > 0) {
            const auto* bytes = reinterpret_cast<const std::uint8_t*>(buffer.data());
            hasher->update({bytes, static_cast<std::size_t>(count)});
        }
    }
    if (!stream.eof()) throw std::runtime_error("I/O failure while hashing file");

    return hasher->finalize();
}

} // namespace cardingest
