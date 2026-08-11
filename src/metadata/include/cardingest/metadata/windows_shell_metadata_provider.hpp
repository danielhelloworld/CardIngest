#pragma once

#include "cardingest/domain/interfaces.hpp"

namespace cardingest {

// Reads metadata through the Windows Property System. The implementation is
// read-only and benefits from codecs/property handlers already installed on
// the machine while preserving unknown timezone semantics.
class WindowsShellMetadataProvider final : public IMetadataProvider {
public:
    void enrich(MediaFile& file, std::stop_token stopToken) const override;
};

} // namespace cardingest
