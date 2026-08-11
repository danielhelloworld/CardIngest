#pragma once

#include "cardingest/domain/types.hpp"

#include <map>

namespace cardingest {

class DirectoryTemplate {
public:
    explicit DirectoryTemplate(std::string pattern =
        "{year}/{date}/{device_type}/{camera_model}/{media_type}");

    [[nodiscard]] std::filesystem::path expand(
        const MediaFile& file,
        const DeviceClassification& classification) const;

    [[nodiscard]] const std::string& pattern() const noexcept;

    static std::string sanitizeComponent(std::string value);

private:
    std::string pattern_;
};

} // namespace cardingest

