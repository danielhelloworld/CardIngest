#pragma once

#include "cardingest/domain/interfaces.hpp"

namespace cardingest {

class RuleBasedDeviceClassifier final : public IDeviceClassifier {
public:
    DeviceClassification classify(
        const VolumeInfo& volume,
        std::span<const MediaFile> files) const override;
};

} // namespace cardingest

