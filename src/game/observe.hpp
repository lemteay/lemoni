#pragma once
#include "match.hpp"

namespace lemoni {
// Adapter boundary: placed board cells and public match state, excluding private RNG and future pieces.
template <class Lookup> PlayerSnapshot public_player(BoardData data, const PlayerState &s, Lookup &&pair_at) {
    PlayerSnapshot out;
    normalize_row14(data);
    out.visible = data;
    out.upper_known = all_upper_known;
    out.phase = s.phase;

    if (s.phase == Phase::Control || s.phase == Phase::LockWait) {
        out.active = s.control.active;
        out.control = s.control;
    }

    for (int i = 0; i < 2; i++) {
        out.next.push_back(pair_at(s.piece_index + (s.phase == Phase::Prepare ? i : i + 1)));
    }

    out.piece_index = s.piece_index;
    out.incoming = s.incoming.total();
    out.confirmed = s.incoming.total(true);
    out.chain = s.chain;
    out.all_clear_bonus = s.all_clear_bonus;
    out.lost = s.lost;
    out.phase_remaining = std::max(0, s.timer);

    if (s.phase == Phase::Split || s.phase == Phase::Gravity || s.phase == Phase::Garbage) {
        out.pending_board = s.pending_board;
    }

    out.attack_carry = s.carry;
    out.unconverted_points = int(s.drop_score);
    out.drawn_frame = s.drawn_frame;

    for (const auto &packet : s.outgoing.packets) {
        out.outgoing.push_back({packet.order, packet.amount, packet.amount, 0, 0, packet.countered});
    }

    return out;
}

template <class Board> GameSnapshot observe(const Match<Board> &match) {
    GameSnapshot out{match.config(), match.frame(), match.outcome(), {}};

    for (int p = 0; p < (match.config().mode == MatchMode::Solo ? 1 : 2); p++) {
        out.players[p] = public_player(match.board(p).data(), match.player(p),
                                       [&](std::uint64_t i) { return match.pair_at(p, i); });
    }

    return out;
}
} // namespace lemoni
