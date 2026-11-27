#include <catch2/catch_test_macros.hpp>

#include "core/playback/play_tracker.hpp"

using mp::core::playback::PlayTracker;

namespace {

// Reports every 100 ms of playing from `fromMs` to `toMs`, as the Player's poll does.
void playThrough(PlayTracker& t, std::uint64_t ticket, std::int64_t fromMs, std::int64_t toMs) {
    for (std::int64_t pos = fromMs; pos <= toMs; pos += 100) {
        t.tick(ticket, pos, true);
    }
}

}  // namespace

TEST_CASE("A play counts after 30 s, or half of a short track", "[play_tracker]") {
    CHECK_FALSE(PlayTracker::counts(29'999, 240'000));
    CHECK(PlayTracker::counts(30'000, 240'000));
    CHECK(PlayTracker::counts(10'000, 20'000));       // a 20 s interlude: half is enough
    CHECK_FALSE(PlayTracker::counts(9'900, 20'000));
    CHECK(PlayTracker::counts(30'000, 0));            // unknown length: 30 s
    CHECK_FALSE(PlayTracker::counts(0, 0));
    CHECK_FALSE(PlayTracker::counts(0, 1));           // nothing heard never counts
}

TEST_CASE("Heard time follows the position while playing", "[play_tracker]") {
    PlayTracker t;
    t.start(7, 42, 200'000, 1'000, 0);
    REQUIRE(t.active());
    playThrough(t, 7, 0, 60'000);
    CHECK(t.heardMs() == 60'000);

    const auto play = t.finish(false);
    REQUIRE(play.has_value());
    CHECK(play->trackId == 42);
    CHECK(play->startedAt == 1'000);
    CHECK(play->playedMs == 60'000);
    CHECK_FALSE(play->completed);
    CHECK_FALSE(t.active());              // finish always ends tracking
    CHECK_FALSE(t.finish(true).has_value());
}

TEST_CASE("Seeks and pauses are not heard time", "[play_tracker]") {
    PlayTracker t;
    t.start(1, 5, 300'000, 0, 0);
    playThrough(t, 1, 0, 10'000);

    SECTION("an announced seek forward") {
        t.seeked();
        t.tick(1, 12'000, true);  // a 2 s jump would pass as a slow poll without seeked()
        playThrough(t, 1, 12'100, 20'000);
        CHECK(t.heardMs() == 10'000 + 8'000);  // 12.0 s to 20.0 s
    }
    SECTION("a big jump without seeked()") {
        t.tick(1, 150'000, true);
        CHECK(t.heardMs() == 10'000);
    }
    SECTION("seeking back and listening again counts twice") {
        t.seeked();
        t.tick(1, 0, true);
        playThrough(t, 1, 0, 10'000);
        CHECK(t.heardMs() == 20'000);
    }
    SECTION("paused") {
        t.tick(1, 10'500, false);  // the position may still move a little as the device drains
        t.tick(1, 10'500, false);
        CHECK(t.heardMs() == 10'000);
        t.tick(1, 10'600, true);   // resumed: from where it stood
        CHECK(t.heardMs() == 10'100);
    }
}

TEST_CASE("Reports for another track are ignored", "[play_tracker]") {
    PlayTracker t;
    t.start(2, 9, 100'000, 0, 0);
    playThrough(t, 2, 0, 1'000);
    t.tick(1, 50'000, true);   // the track before, still reported after the switch
    t.tick(3, 500, true);      // the next one, before its start event arrived
    CHECK(t.heardMs() == 1'000);
}

TEST_CASE("Completed plays are topped up to the end; short ones are dropped", "[play_tracker]") {
    PlayTracker t;
    t.start(4, 3, 40'000, 0, 0);
    playThrough(t, 4, 0, 39'900);
    const auto play = t.finish(true);
    REQUIRE(play.has_value());
    CHECK(play->playedMs == 40'000);  // the last 100 ms before the gapless switch
    CHECK(play->completed);

    t.start(5, 3, 240'000, 0, 0);
    playThrough(t, 5, 0, 12'000);
    CHECK_FALSE(t.finish(false).has_value());  // a skip after 12 s
}

TEST_CASE("Files outside the library are not tracked", "[play_tracker]") {
    PlayTracker t;
    t.start(1, 0, 100'000, 0, 0);
    CHECK_FALSE(t.active());
    playThrough(t, 1, 0, 60'000);
    CHECK_FALSE(t.finish(true).has_value());
}

TEST_CASE("Starting a new track drops the open one", "[play_tracker]") {
    PlayTracker t;
    t.start(1, 10, 100'000, 0, 0);
    playThrough(t, 1, 0, 50'000);
    t.start(2, 11, 100'000, 60, 0);  // the owner did not call finish(): nothing of track 10 leaks into 11
    CHECK(t.heardMs() == 0);
    CHECK(t.ticket() == 2);
}
