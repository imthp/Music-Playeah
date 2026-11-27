#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <vector>

namespace mp::core::playback {

// One entry of the queue. The caller keeps the payload (path, title, ...) and finds it by `uid`.
struct QueueItem {
    std::uint64_t uid = 0;   // unique among the items of one queue; the engine's track id comes from it
    std::uint64_t unit = 0;  // 0 = stands alone. Items with the same non-zero unit that sit side by side
                             // are one unit (the movements of one recording of a work, SPEC §7b): shuffle never splits it.
};

enum class RepeatMode { Off, All, One };

// The play queue (SPEC §2, D20, D21, D24, D55). Qt-free; the Player (src/app) owns one and feeds the engine from it.
//
// Two orders are kept:
//   natural: the order the items were put in (album order, playlist order, plus what the user added)
//   play:    what plays. Equal to natural while shuffle is off.
// Shuffle moves whole units: a work's movements stay together and in order, single tracks are units of one.
// The current unit stays first, everything else is shuffled. Turning shuffle off goes back to natural order,
// continuing from the current item.
//
// End of queue is a stop (repeat Off); the queue never invents anything to play (D20).
// Not thread-safe: UI thread only.
class PlayQueue {
public:
    // seed 0 = a random seed; tests pass a fixed one.
    explicit PlayQueue(std::uint64_t seed = 0);

    // ---- building
    // Replaces everything. `start` is an index into `items`; the queue's current item is that one.
    void reset(std::vector<QueueItem> items, std::size_t start);
    // Inserts right after the current unit (a work is never split by "play next"); with no current item, at the end.
    void playNext(const std::vector<QueueItem>& items);
    void append(const std::vector<QueueItem>& items);
    // Removes an item that is not the current one. False if it is unknown or current.
    bool remove(std::uint64_t uid);
    // Moves an upcoming item to `toPlayIndex` (an index into play order, clamped to after the current item).
    // False if the item is unknown, current or already played.
    bool moveUpcoming(std::uint64_t uid, std::size_t toPlayIndex);
    // Moves `count` upcoming items, starting with `firstUid`, as one block so that it lands in front of the item that is at
    // play index `before` now (`before` = size() puts it at the end); clamped to after the current item. The queue panel
    // drags a whole work this way. False if the block is not all upcoming, or the move changes nothing.
    bool moveUpcomingBlock(std::uint64_t firstUid, std::size_t count, std::size_t before);
    // Drops everything after the current item.
    void clearUpcoming();
    void clear();

    // ---- modes
    void setShuffle(bool on);
    void setRepeat(RepeatMode mode);
    bool shuffle() const { return shuffle_; }
    RepeatMode repeat() const { return repeat_; }

    // ---- reading
    bool empty() const { return order_.empty(); }
    std::size_t size() const { return order_.size(); }
    const std::vector<QueueItem>& items() const { return order_; }  // play order
    std::optional<std::size_t> position() const { return pos_; }   // index into items()
    std::optional<QueueItem> current() const;
    std::optional<std::size_t> indexOf(std::uint64_t uid) const;   // in play order

    // ---- moving
    // Makes `uid` current (a click in the queue). False if unknown.
    bool jumpTo(std::uint64_t uid);
    // What plays after the current item when it ends by itself (the engine's look-ahead). Repeat One: the same item again.
    // nullopt at the end of the queue with repeat Off.
    std::optional<QueueItem> peekNext() const;
    // The user presses next, or the track ended (`automatic`). Moves on and returns the new current item;
    // nullopt (and nothing changes) at the end of the queue with repeat Off.
    // Repeat One only repeats on `automatic`; a pressed Next goes on to the following item.
    std::optional<QueueItem> advance(bool automatic);
    // The item before the current one, or nullopt at the start (the caller then restarts the track).
    std::optional<QueueItem> previous();

private:
    using Units = std::vector<std::vector<QueueItem>>;
    static Units splitUnits(const std::vector<QueueItem>& items);
    void shuffleUnits(Units& units) const;
    std::size_t unitEnd(const std::vector<QueueItem>& list, std::size_t index) const;    // one past the unit holding index
    std::size_t unitBegin(const std::vector<QueueItem>& list, std::size_t index) const;  // first index of that unit
    void rebuildShuffled();
    const std::vector<QueueItem>& nextCycle() const;
    void invalidateCycle() { cycleValid_ = false; }

    std::vector<QueueItem> natural_;
    std::vector<QueueItem> order_;
    std::optional<std::size_t> pos_;  // into order_
    bool shuffle_ = false;
    RepeatMode repeat_ = RepeatMode::Off;
    mutable std::mt19937_64 rng_;
    // Repeat All + shuffle: the next lap, decided early so peekNext() and advance() agree.
    mutable std::vector<QueueItem> cycle_;
    mutable bool cycleValid_ = false;
};

}  // namespace mp::core::playback
