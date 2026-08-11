#pragma once

#include "cardingest/domain/interfaces.hpp"

#include <cstddef>

namespace cardingest {

class Blake3HashProvider final : public IHashProvider {
public:
    explicit Blake3HashProvider(std::size_t bufferSize = 1024 * 1024);

    std::string algorithm() const override;
    std::unique_ptr<IncrementalHasher> createIncremental() const override;
    std::string hashFile(
        const std::filesystem::path& path,
        std::stop_token stopToken) const override;

private:
    std::size_t bufferSize_;
};

} // namespace cardingest
