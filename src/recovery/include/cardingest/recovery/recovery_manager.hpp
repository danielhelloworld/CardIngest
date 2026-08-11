#pragma once

#include "cardingest/catalog/sqlite_catalog.hpp"

namespace cardingest {

enum class RecoveryDisposition {
    CommittedExistingDestination,
    CommittedVerifiedPartial,
    RestartRequired,
    SourceUnavailable,
    DestinationConflict,
    CorruptPartial
};

struct RecoveryResult {
    std::int64_t jobId{0};
    RecoveryDisposition disposition{RecoveryDisposition::RestartRequired};
    std::string detail;
};

class RecoveryManager {
public:
    RecoveryManager(SQLiteCatalog& catalog, std::shared_ptr<const IHashProvider> hashProvider);

    [[nodiscard]] std::vector<RecoveryResult> reconcile(
        const std::filesystem::path& sourceRoot,
        std::stop_token stopToken,
        std::optional<std::string> deviceId = std::nullopt);

private:
    RecoveryResult reconcileOne(
        const CopyJobRecord& job,
        const std::filesystem::path& sourceRoot,
        std::stop_token stopToken);

    SQLiteCatalog& catalog_;
    std::shared_ptr<const IHashProvider> hashProvider_;
};

} // namespace cardingest
