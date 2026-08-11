#pragma once

#include "cardingest/domain/interfaces.hpp"
#include "cardingest/planner/directory_template.hpp"

namespace cardingest {

class ImportPlanner final : public IImportPlanner {
public:
    explicit ImportPlanner(
        DirectoryTemplate directoryTemplate = DirectoryTemplate{},
        bool normalizedNaming = false);

    std::vector<ImportPlanEntry> plan(
        const VolumeInfo& volume,
        const DeviceClassification& classification,
        std::span<const MediaFile> files,
        const std::filesystem::path& destinationRoot,
        std::span<const KnownFileRecord> knownFiles) const override;

private:
    DirectoryTemplate directoryTemplate_;
    bool normalizedNaming_{false};
};

} // namespace cardingest
