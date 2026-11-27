#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <vector>

#include "core/playback/play_queue.hpp"

using namespace mp::core::playback;

namespace {

// uids 1..n, each alone.
std::vector<QueueItem> singles(std::uint64_t n, std::uint64_t firstUid = 1) {
    std::vector<QueueItem> v;
    for (std::uint64_t i = 0; i < n; ++i) {
        v.push_back({firstUid + i, 0});
    }
    return v;
}

// A mix: 1, then work 100 (uids 2-5), 6, work 200 (uids 7-9), 10.
std::vector<QueueItem> mixed() {
    return {{1, 0}, {2, 100}, {3, 100}, {4, 100}, {5, 100}, {6, 0}, {7, 200}, {8, 200}, {9, 200}, {10, 0}};
}

std::vector<std::uint64_t> uids(const std::vector<QueueItem>& items) {
    std::vector<std::uint64_t> v;
    for (const auto& i : items) {
        v.push_back(i.uid);
    }
    return v;
}

using Uids = std::vector<std::uint64_t>;

// Plays the queue to its end with automatic advances; returns the uids in the order they played.
Uids playThrough(PlayQueue& q) {
    Uids out;
    if (auto c = q.current()) {
        out.push_back(c->uid);
    }
    while (auto n = q.advance(true)) {
        out.push_back(n->uid);
        if (out.size() > 1000) {
            break;
        }
    }
    return out;
}

// True when every unit's items are side by side and in their original relative order.
bool unitsStayWhole(const std::vector<QueueItem>& order, const std::vector<QueueItem>& original) {
    std::map<std::uint64_t, Uids> expected;
    for (const auto& i : original) {
        if (i.unit != 0) {
            expected[i.unit].push_back(i.uid);
        }
    }
    for (const auto& [unit, wanted] : expected) {
        Uids got;
        std::size_t firstAt = order.size();
        for (std::size_t i = 0; i < order.size(); ++i) {
            if (order[i].unit == unit) {
                if (firstAt == order.size()) {
                    firstAt = i;
                }
                got.push_back(order[i].uid);
                if (i != firstAt + got.size() - 1) {
                    return false;  // a gap inside the unit
                }
            }
        }
        if (got != wanted) {
            return false;
        }
    }
    return true;
}

}  // namespace

TEST_CASE("A queue plays in order and stops at the end", "[queue]") {
    PlayQueue q(1);
    q.reset(singles(4), 0);
    CHECK(playThrough(q) == Uids{1, 2, 3, 4});
    CHECK(q.current()->uid == 4);  // stays on the last item; the caller stops
    CHECK_FALSE(q.advance(false).has_value());
    CHECK_FALSE(q.peekNext().has_value());
}

TEST_CASE("Starting in the middle", "[queue]") {
    PlayQueue q(1);
    q.reset(singles(5), 2);
    CHECK(q.current()->uid == 3);
    CHECK(playThrough(q) == Uids{3, 4, 5});
    q.reset(singles(3), 99);  // out of range: clamped to the last item
    CHECK(q.current()->uid == 3);
    q.reset({}, 0);
    CHECK_FALSE(q.current().has_value());
    CHECK_FALSE(q.advance(true).has_value());
}

TEST_CASE("peekNext is what advance gives", "[queue]") {
    PlayQueue q(1);
    q.reset(singles(3), 0);
    for (int i = 0; i < 2; ++i) {
        const auto peek = q.peekNext();
        const auto got = q.advance(true);
        REQUIRE(peek.has_value());
        REQUIRE(got.has_value());
        CHECK(peek->uid == got->uid);
    }
}

TEST_CASE("Previous goes back and stops at the start", "[queue]") {
    PlayQueue q(1);
    q.reset(singles(3), 2);
    CHECK(q.previous()->uid == 2);
    CHECK(q.previous()->uid == 1);
    CHECK_FALSE(q.previous().has_value());
    CHECK(q.current()->uid == 1);
}

TEST_CASE("Repeat All starts a new lap", "[queue][repeat]") {
    PlayQueue q(1);
    q.reset(singles(3), 0);
    q.setRepeat(RepeatMode::All);
    CHECK(q.advance(true)->uid == 2);
    CHECK(q.advance(true)->uid == 3);
    CHECK(q.peekNext()->uid == 1);
    CHECK(q.advance(true)->uid == 1);
    CHECK(q.position() == 0);
    CHECK(q.advance(true)->uid == 2);
}

TEST_CASE("A single item repeating all plays itself again", "[queue][repeat]") {
    PlayQueue q(1);
    q.reset(singles(1), 0);
    q.setRepeat(RepeatMode::All);
    CHECK(q.peekNext()->uid == 1);
    CHECK(q.advance(true)->uid == 1);
}

TEST_CASE("Repeat One repeats on its own but Next moves on", "[queue][repeat]") {
    PlayQueue q(1);
    q.reset(singles(3), 1);
    q.setRepeat(RepeatMode::One);
    CHECK(q.peekNext()->uid == 2);
    CHECK(q.advance(true)->uid == 2);
    CHECK(q.advance(true)->uid == 2);
    CHECK(q.advance(false)->uid == 3);  // the Next button
    CHECK(q.advance(true)->uid == 3);
    CHECK(q.advance(false)->uid == 1);  // Next after the last item wraps with repeat on
}

TEST_CASE("Shuffle keeps units whole and the current unit first", "[queue][shuffle]") {
    for (std::uint64_t seed = 1; seed <= 200; ++seed) {
        PlayQueue q(seed);
        q.reset(mixed(), 2);  // item 3, inside work 100
        q.setShuffle(true);

        REQUIRE(q.size() == 10);
        CHECK(unitsStayWhole(q.items(), mixed()));
        // Work 100 is the first unit, in order, and item 3 is current inside it.
        CHECK(uids({q.items()[0], q.items()[1], q.items()[2], q.items()[3]}) == Uids{2, 3, 4, 5});
        CHECK(q.current()->uid == 3);
        CHECK(q.position() == 1);
        // Nothing lost or doubled.
        const auto all = uids(q.items());
        CHECK(std::set<std::uint64_t>(all.begin(), all.end()).size() == 10);
    }
}

TEST_CASE("Shuffle really changes the order (not always the original)", "[queue][shuffle]") {
    std::set<Uids> seen;
    for (std::uint64_t seed = 1; seed <= 50; ++seed) {
        PlayQueue q(seed);
        q.reset(singles(8), 0);
        q.setShuffle(true);
        seen.insert(uids(q.items()));
    }
    CHECK(seen.size() > 10);
}

TEST_CASE("Turning shuffle off goes back to natural order from the current item", "[queue][shuffle]") {
    PlayQueue q(7);
    q.reset(singles(6), 0);
    q.setShuffle(true);
    q.advance(true);
    q.advance(true);
    const auto here = q.current()->uid;
    q.setShuffle(false);
    CHECK(q.current()->uid == here);
    CHECK(uids(q.items()) == Uids{1, 2, 3, 4, 5, 6});
    CHECK(q.position() == here - 1);
    CHECK(playThrough(q).back() == 6);
}

TEST_CASE("Shuffled playback plays every item exactly once", "[queue][shuffle]") {
    PlayQueue q(11);
    q.reset(mixed(), 0);
    q.setShuffle(true);
    auto order = playThrough(q);
    CHECK(order.size() == 10);
    std::sort(order.begin(), order.end());
    CHECK(order == Uids{1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
}

TEST_CASE("Starting a shuffled queue keeps the chosen item first", "[queue][shuffle]") {
    PlayQueue q(3);
    q.setShuffle(true);
    q.reset(singles(10), 4);
    CHECK(q.current()->uid == 5);
    CHECK(q.position() == 0);
    CHECK(q.items().front().uid == 5);
}

TEST_CASE("Repeat All with shuffle: a new lap is a new shuffle, whole units, not opening with the last unit", "[queue][shuffle][repeat]") {
    for (std::uint64_t seed = 1; seed <= 100; ++seed) {
        PlayQueue q(seed);
        q.reset(mixed(), 0);
        q.setShuffle(true);
        q.setRepeat(RepeatMode::All);
        for (std::size_t i = 0; i < 9; ++i) {
            q.advance(true);
        }
        const auto lastPlayed = q.current()->uid;
        const auto peek = q.peekNext();
        REQUIRE(peek.has_value());
        const auto got = q.advance(true);
        REQUIRE(got.has_value());
        CHECK(peek->uid == got->uid);          // look-ahead and the real move agree
        CHECK(got->uid != lastPlayed);         // a lap does not start with what just played
        CHECK(q.position() == 0);
        CHECK(q.size() == 10);
        CHECK(unitsStayWhole(q.items(), mixed()));
    }
}

TEST_CASE("Play next goes after the current unit, never inside a work", "[queue][edit]") {
    PlayQueue q(1);
    q.reset(mixed(), 2);  // item 3 of work 100 (items 2-5)
    q.playNext(singles(2, 50));
    CHECK(uids(q.items()) == Uids{1, 2, 3, 4, 5, 50, 51, 6, 7, 8, 9, 10});
    CHECK(q.current()->uid == 3);
    CHECK(q.position() == 2);

    // Without a current item it just appends.
    PlayQueue empty(1);
    empty.playNext(singles(2));
    CHECK(uids(empty.items()) == Uids{1, 2});
}

TEST_CASE("Play next while shuffled, then unshuffle, keeps the added items after the current one", "[queue][edit][shuffle]") {
    PlayQueue q(5);
    q.reset(singles(6), 1);  // item 2
    q.setShuffle(true);
    q.playNext(singles(1, 99));
    CHECK(q.items()[q.position().value() + 1].uid == 99);
    q.setShuffle(false);
    CHECK(uids(q.items()) == Uids{1, 2, 99, 3, 4, 5, 6});
    CHECK(q.current()->uid == 2);
}

TEST_CASE("Append goes to the end", "[queue][edit]") {
    PlayQueue q(1);
    q.reset(singles(2), 0);
    q.append(singles(2, 10));
    CHECK(uids(q.items()) == Uids{1, 2, 10, 11});
    CHECK(playThrough(q) == Uids{1, 2, 10, 11});
}

TEST_CASE("Remove keeps the current item and the position right", "[queue][edit]") {
    PlayQueue q(1);
    q.reset(singles(5), 2);  // item 3
    CHECK_FALSE(q.remove(3));   // the current one stays
    CHECK_FALSE(q.remove(77));  // unknown
    CHECK(q.remove(1));         // played already: the position shifts back
    CHECK(q.current()->uid == 3);
    CHECK(q.position() == 1);
    CHECK(q.remove(4));
    CHECK(uids(q.items()) == Uids{2, 3, 5});
    q.setShuffle(true);
    q.setShuffle(false);
    CHECK(uids(q.items()) == Uids{2, 3, 5});  // gone from the natural order too
}

TEST_CASE("Move an upcoming item", "[queue][edit]") {
    PlayQueue q(1);
    q.reset(singles(5), 0);
    CHECK(q.moveUpcoming(5, 1));
    CHECK(uids(q.items()) == Uids{1, 5, 2, 3, 4});
    CHECK(q.moveUpcoming(5, 99));  // clamped to the end
    CHECK(uids(q.items()) == Uids{1, 2, 3, 4, 5});
    CHECK(q.moveUpcoming(3, 0));   // clamped to just after the current item
    CHECK(uids(q.items()) == Uids{1, 3, 2, 4, 5});
    CHECK_FALSE(q.moveUpcoming(1, 3));  // the current item
    q.advance(true);
    CHECK_FALSE(q.moveUpcoming(1, 3));  // already played
    CHECK_FALSE(q.moveUpcoming(42, 3));
}

TEST_CASE("Move a block of upcoming items (a whole work)", "[queue][edit]") {
    PlayQueue q(1);
    q.reset(mixed(), 0);  // 1 | 2 3 4 5 (work 100) | 6 | 7 8 9 (work 200) | 10
    // work 200 in front of work 100
    CHECK(q.moveUpcomingBlock(7, 3, 1));
    CHECK(uids(q.items()) == Uids{1, 7, 8, 9, 2, 3, 4, 5, 6, 10});
    // work 100 to the end
    CHECK(q.moveUpcomingBlock(2, 4, 10));
    CHECK(uids(q.items()) == Uids{1, 7, 8, 9, 6, 10, 2, 3, 4, 5});
    // in front of the item right after it, or of itself: no change
    CHECK_FALSE(q.moveUpcomingBlock(7, 3, 4));
    CHECK_FALSE(q.moveUpcomingBlock(7, 3, 1));
    CHECK_FALSE(q.moveUpcomingBlock(7, 3, 2));
    // a target before the current item is clamped to just after it
    CHECK(q.moveUpcomingBlock(6, 2, 0));
    CHECK(uids(q.items()) == Uids{1, 6, 10, 7, 8, 9, 2, 3, 4, 5});
    // a single item is a block of one, moving down
    CHECK(q.moveUpcomingBlock(6, 1, 6));
    CHECK(uids(q.items()) == Uids{1, 10, 7, 8, 9, 6, 2, 3, 4, 5});
    // refused: the current item, a block running past the end, unknown, empty
    CHECK_FALSE(q.moveUpcomingBlock(1, 2, 5));
    CHECK_FALSE(q.moveUpcomingBlock(4, 9, 1));
    CHECK_FALSE(q.moveUpcomingBlock(42, 1, 1));
    CHECK_FALSE(q.moveUpcomingBlock(10, 0, 5));
    // the move is what plays
    CHECK(playThrough(q) == Uids{1, 10, 7, 8, 9, 6, 2, 3, 4, 5});
}

TEST_CASE("Moving a block keeps natural order in step when shuffle is off", "[queue][edit][shuffle]") {
    PlayQueue q(3);
    q.reset(mixed(), 0);
    CHECK(q.moveUpcomingBlock(7, 3, 1));
    q.setShuffle(true);
    q.setShuffle(false);  // back to natural order: the move is kept
    CHECK(uids(q.items()) == Uids{1, 7, 8, 9, 2, 3, 4, 5, 6, 10});
}

TEST_CASE("Clear upcoming leaves what is playing and what played", "[queue][edit]") {
    PlayQueue q(1);
    q.reset(singles(5), 2);
    q.clearUpcoming();
    CHECK(uids(q.items()) == Uids{1, 2, 3});
    CHECK_FALSE(q.advance(true).has_value());
    q.setShuffle(true);
    q.setShuffle(false);
    CHECK(uids(q.items()) == Uids{1, 2, 3});

    q.clear();
    CHECK(q.empty());
    CHECK_FALSE(q.current().has_value());
}

TEST_CASE("Jumping to an item makes it current; unknown items are refused", "[queue]") {
    PlayQueue q(1);
    q.reset(singles(5), 0);
    CHECK(q.jumpTo(4));
    CHECK(q.current()->uid == 4);
    CHECK(q.advance(true)->uid == 5);
    CHECK_FALSE(q.jumpTo(99));
    CHECK(q.current()->uid == 5);
}
