#pragma once

#include "cardingest/domain/interfaces.hpp"

namespace cardingest {

class WindowsVolumeInspector final : public IVolumeInspector {
public:
    std::optional<VolumeInfo> inspect(const std::filesystem::path& root) const override;
    [[nodiscard]] std::vector<VolumeInfo> enumerateMountedVolumes() const;
};

} // namespace cardingest

