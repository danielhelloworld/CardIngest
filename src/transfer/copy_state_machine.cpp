#include "cardingest/transfer/copy_state_machine.hpp"

namespace cardingest {

CopyStateMachine::CopyStateMachine(const CopyState initial) noexcept : state_(initial) {}

CopyState CopyStateMachine::state() const noexcept {
    return state_;
}

bool CopyStateMachine::canTransitionTo(const CopyState next) const noexcept {
    if (next == CopyState::Failed || next == CopyState::Cancelled) {
        return state_ != CopyState::Committed && state_ != CopyState::Cancelled;
    }
    switch (state_) {
    case CopyState::Discovered: return next == CopyState::Planned;
    case CopyState::Planned: return next == CopyState::Copying;
    case CopyState::Copying: return next == CopyState::SourceHashed || next == CopyState::Paused;
    case CopyState::Paused: return next == CopyState::Copying;
    case CopyState::SourceHashed: return next == CopyState::DestinationVerifying;
    case CopyState::DestinationVerifying: return next == CopyState::Verified;
    case CopyState::Verified: return next == CopyState::Committed;
    case CopyState::Failed:
    case CopyState::Cancelled: return next == CopyState::Planned;
    case CopyState::Committed: return false;
    }
    return false;
}

void CopyStateMachine::transitionTo(const CopyState next) {
    if (!canTransitionTo(next)) throw InvalidCopyTransition("Invalid copy state transition");
    state_ = next;
}

} // namespace cardingest
