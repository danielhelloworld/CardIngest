#pragma once

#include "cardingest/domain/interfaces.hpp"

#include <memory>

namespace cardingest {

class FilesystemMediaScanner final : public IMediaScanner {
public:
    explicit FilesystemMediaScanner(std::shared_ptr<const IMetadataProvider> metadataProvider = {});

    std::vector<MediaFile> scan(
        const std::filesystem::path& root,
        std::stop_token stopToken) const override;

    static MediaType mediaTypeForExtension(std::string extension);

private:
    std::shared_ptr<const IMetadataProvider> metadataProvider_;
};

} // namespace cardingest

