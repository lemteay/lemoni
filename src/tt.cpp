#include "tt.hpp"

namespace lemoni {
std::uint64_t state_hash(const State &state) {
    auto hash = board_data_hash(state.board);
    hash = hash_combine(hash, state.frames);
    hash = hash_combine(hash, state.score);
    hash = hash_combine(hash, state.best_chain_score);
    hash = hash_combine(hash, state.charged_frames);
    hash = hash_combine(hash, state.split_frames);
    hash = hash_combine(hash, state.terminal);

    return hash_fold(hash);
}
} // namespace lemoni
