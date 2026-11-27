#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

#include "core/playback/list_diff.hpp"

using mp::core::playback::diffLists;
using mp::core::playback::ListEdit;
using Ids = std::vector<std::uint64_t>;
using Kind = ListEdit::Kind;

namespace {

// Applies an edit the way a list model does, to check that the edit really turns `before` into `after`.
Ids apply(const Ids& before, const Ids& after, const ListEdit& e) {
    Ids out = before;
    switch (e.kind) {
        case Kind::None:
            break;
        case Kind::Insert:
            out.insert(out.begin() + static_cast<std::ptrdiff_t>(e.at), after.begin() + static_cast<std::ptrdiff_t>(e.at),
                       after.begin() + static_cast<std::ptrdiff_t>(e.at + e.inserted));
            break;
        case Kind::Remove:
            out.erase(out.begin() + static_cast<std::ptrdiff_t>(e.at), out.begin() + static_cast<std::ptrdiff_t>(e.at + e.removed));
            break;
        case Kind::Move: {
            const auto value = out[e.at];
            out.erase(out.begin() + static_cast<std::ptrdiff_t>(e.at));
            out.insert(out.begin() + static_cast<std::ptrdiff_t>(e.to), value);
            break;
        }
        case Kind::Replace:
            out.erase(out.begin() + static_cast<std::ptrdiff_t>(e.at), out.begin() + static_cast<std::ptrdiff_t>(e.at + e.removed));
            out.insert(out.begin() + static_cast<std::ptrdiff_t>(e.at), after.begin() + static_cast<std::ptrdiff_t>(e.at),
                       after.begin() + static_cast<std::ptrdiff_t>(e.at + e.inserted));
            break;
    }
    return out;
}

}  // namespace

TEST_CASE("List diff: no change", "[list_diff]") {
    CHECK(diffLists({}, {}).kind == Kind::None);
    CHECK(diffLists({1, 2, 3}, {1, 2, 3}).kind == Kind::None);
}

TEST_CASE("List diff: a track started (first row gone)", "[list_diff]") {
    const auto e = diffLists({2, 3, 4}, {3, 4});
    CHECK(e.kind == Kind::Remove);
    CHECK(e.at == 0);
    CHECK(e.removed == 1);
}

TEST_CASE("List diff: one removed from the middle, several removed at the end", "[list_diff]") {
    auto e = diffLists({1, 2, 3, 4}, {1, 3, 4});
    CHECK(e.kind == Kind::Remove);
    CHECK(e.at == 1);
    CHECK(e.removed == 1);
    e = diffLists({1, 2, 3, 4}, {1});
    CHECK(e.kind == Kind::Remove);
    CHECK(e.at == 1);
    CHECK(e.removed == 3);
    e = diffLists({1, 2, 3}, {});
    CHECK(e.kind == Kind::Remove);
    CHECK(e.removed == 3);
}

TEST_CASE("List diff: inserts", "[list_diff]") {
    auto e = diffLists({1, 2}, {1, 2, 3, 4});
    CHECK(e.kind == Kind::Insert);
    CHECK(e.at == 2);
    CHECK(e.inserted == 2);
    e = diffLists({1, 2}, {9, 1, 2});
    CHECK(e.kind == Kind::Insert);
    CHECK(e.at == 0);
    e = diffLists({}, {5, 6});
    CHECK(e.kind == Kind::Insert);
    CHECK(e.inserted == 2);
}

TEST_CASE("List diff: a dragged row is a move, not a remove and an insert", "[list_diff]") {
    auto e = diffLists({1, 2, 3, 4, 5}, {1, 3, 4, 2, 5});  // 2 dragged down two places
    CHECK(e.kind == Kind::Move);
    CHECK(e.at == 1);
    CHECK(e.to == 3);
    e = diffLists({1, 2, 3, 4, 5}, {1, 4, 2, 3, 5});  // 4 dragged up two places
    CHECK(e.kind == Kind::Move);
    CHECK(e.at == 3);
    CHECK(e.to == 1);
    e = diffLists({1, 2}, {2, 1});  // swap of two neighbours: one of them moved
    CHECK(e.kind == Kind::Move);
    CHECK(apply({1, 2}, {2, 1}, e) == Ids{2, 1});
}

TEST_CASE("List diff: anything else is a replace", "[list_diff]") {
    auto e = diffLists({1, 2, 3}, {3, 2, 1});  // shuffled: not a single move
    CHECK(e.kind == Kind::Replace);
    e = diffLists({1, 2, 3}, {1, 9, 3});  // one row swapped for a different one
    CHECK(e.kind == Kind::Replace);
    CHECK(e.at == 1);
    CHECK(e.removed == 1);
    CHECK(e.inserted == 1);
    e = diffLists({1, 2}, {3, 4, 5});
    CHECK(e.kind == Kind::Replace);
    CHECK(e.removed == 2);
    CHECK(e.inserted == 3);
}

TEST_CASE("List diff: repeated ids still give an edit that works", "[list_diff]") {
    // The same id can appear twice (a track queued twice has two uids in the queue, but the diff must not rely on that).
    for (const auto& pair : {std::pair<Ids, Ids>{{1, 1, 1}, {1, 1}}, {{1, 2, 1}, {1, 1, 2}}, {{2, 1, 1}, {1, 1, 2}}, {{1, 1}, {1, 1, 1}}}) {
        const auto e = diffLists(pair.first, pair.second);
        CHECK(apply(pair.first, pair.second, e) == pair.second);
    }
}

TEST_CASE("List diff: random lists always turn into each other", "[list_diff]") {
    std::mt19937 rng(12345);
    for (int round = 0; round < 3000; ++round) {
        const auto len = [&] { return static_cast<std::size_t>(rng() % 9); };
        Ids before(len());
        Ids after(len());
        for (auto& v : before) v = rng() % 5;  // few distinct values: plenty of repeats
        for (auto& v : after) v = rng() % 5;
        const auto e = diffLists(before, after);
        REQUIRE(apply(before, after, e) == after);
    }
    // and every single-row edit of a distinct list is recognised as the cheap kind
    for (std::size_t n = 2; n <= 8; ++n) {
        Ids base(n);
        for (std::size_t i = 0; i < n; ++i) base[i] = i + 1;
        for (std::size_t from = 0; from < n; ++from) {
            for (std::size_t to = 0; to < n; ++to) {
                Ids moved = base;
                const auto value = moved[from];
                moved.erase(moved.begin() + static_cast<std::ptrdiff_t>(from));
                moved.insert(moved.begin() + static_cast<std::ptrdiff_t>(to), value);
                const auto e = diffLists(base, moved);
                if (from == to) {
                    CHECK(e.kind == Kind::None);
                } else {
                    CHECK(e.kind == Kind::Move);
                    CHECK(apply(base, moved, e) == moved);
                }
            }
        }
    }
}
