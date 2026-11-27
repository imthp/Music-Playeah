#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mp::core::playback {

// The smallest change that turns one list of ids into another, for a list view that must keep its scroll position when
// the queue changes (a track started, one was removed, added, dragged to a new place). Qt-free so it can be tested.
//
// Everything that is the same at the start and at the end is left alone; what is left in the middle is one of
//   Insert   rows `at` .. `at + inserted - 1` are new
//   Remove   rows `at` .. `at + removed - 1` are gone
//   Move     the one row at `at` (in `before`) now sits at `to` (in `after`); the rows between shifted by one
//   Replace  `removed` rows at `at` became `inserted` other rows (anything else)
struct ListEdit {
    enum class Kind { None, Insert, Remove, Move, Replace };
    Kind kind = Kind::None;
    std::size_t at = 0;
    std::size_t removed = 0;
    std::size_t inserted = 0;
    std::size_t to = 0;
};

inline ListEdit diffLists(const std::vector<std::uint64_t>& before, const std::vector<std::uint64_t>& after) {
    std::size_t head = 0;
    while (head < before.size() && head < after.size() && before[head] == after[head]) {
        ++head;
    }
    std::size_t tail = 0;
    while (tail < before.size() - head && tail < after.size() - head &&
           before[before.size() - 1 - tail] == after[after.size() - 1 - tail]) {
        ++tail;
    }
    const std::size_t oldCount = before.size() - head - tail;  // rows of `before` that differ
    const std::size_t newCount = after.size() - head - tail;

    ListEdit edit;
    edit.at = head;
    if (oldCount == 0 && newCount == 0) {
        return edit;  // None
    }
    if (oldCount == 0) {
        edit.kind = ListEdit::Kind::Insert;
        edit.inserted = newCount;
        return edit;
    }
    if (newCount == 0) {
        edit.kind = ListEdit::Kind::Remove;
        edit.removed = oldCount;
        return edit;
    }
    if (oldCount == newCount && oldCount >= 2) {
        const auto b = before.begin() + static_cast<std::ptrdiff_t>(head);
        const auto a = after.begin() + static_cast<std::ptrdiff_t>(head);
        const auto n = static_cast<std::ptrdiff_t>(oldCount);
        // The first row went to the end of the span (moved down), or the last row to the start (moved up).
        if (*b == *(a + n - 1) && std::equal(b + 1, b + n, a)) {
            edit.kind = ListEdit::Kind::Move;
            edit.to = head + oldCount - 1;
            return edit;
        }
        if (*(b + n - 1) == *a && std::equal(b, b + n - 1, a + 1)) {
            edit.kind = ListEdit::Kind::Move;
            edit.at = head + oldCount - 1;
            edit.to = head;
            return edit;
        }
    }
    edit.kind = ListEdit::Kind::Replace;
    edit.removed = oldCount;
    edit.inserted = newCount;
    return edit;
}

}  // namespace mp::core::playback
