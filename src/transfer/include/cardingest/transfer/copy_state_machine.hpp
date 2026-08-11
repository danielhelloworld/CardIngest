#pragma once

#include "cardingest/domain/types.hpp"

#include <stdexcept>

namespace cardingest {

class InvalidCopyTransition final : public std::logic_error {
public:
    using std::logic_error::logic_error;
};

class CopyStateMachine {
public:
    explicit CopyStateMachine(CopyState initial = CopyState::Discovered) noexcept;

    [[nodiscard]] CopyState state() const noexcept;
    [[nodiscard]] bool canTransitionTo(CopyState next) const noexcept;
    void transitionTo(CopyState next);

private:
    CopyState state_;
};

} // namespace cardingest

