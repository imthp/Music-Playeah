#include "core/playback/play_queue.hpp"

#include <algorithm>
#include <iterator>
#include <unordered_set>
#include <utility>

namespace mp::core::playback {

namespace {

std::uint64_t pickSeed(std::uint64_t seed) {
    if (seed != 0) {
        return seed;
    }
    std::random_device rd;
    return (static_cast<std::uint64_t>(rd()) << 32) ^ rd();
}

std::optional<std::size_t> findUid(const std::vector<QueueItem>& list, std::uint64_t uid) {
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (list[i].uid == uid) {
            return i;
        }
    }
    return std::nullopt;
}

void eraseUid(std::vector<QueueItem>& list, std::uint64_t uid) {
    std::erase_if(list, [uid](const QueueItem& item) { return item.uid == uid; });
}

}  // namespace

PlayQueue::PlayQueue(std::uint64_t seed) : rng_(pickSeed(seed)) {}

// ------------------------------------------------------------------ units

PlayQueue::Units PlayQueue::splitUnits(const std::vector<QueueItem>& items) {
    Units units;
    for (std::size_t i = 0; i < items.size();) {
        std::size_t j = i + 1;
        while (items[i].unit != 0 && j < items.size() && items[j].unit == items[i].unit) {
            ++j;
        }
        units.emplace_back(items.begin() + static_cast<std::ptrdiff_t>(i), items.begin() + static_cast<std::ptrdiff_t>(j));
        i = j;
    }
    return units;
}

std::size_t PlayQueue::unitEnd(const std::vector<QueueItem>& list, std::size_t index) const {
    std::size_t j = index + 1;
    while (list[index].unit != 0 && j < list.size() && list[j].unit == list[index].unit) {
        ++j;
    }
    return j;
}

std::size_t PlayQueue::unitBegin(const std::vector<QueueItem>& list, std::size_t index) const {
    std::size_t i = index;
    while (list[index].unit != 0 && i > 0 && list[i - 1].unit == list[index].unit) {
        --i;
    }
    return i;
}

void PlayQueue::shuffleUnits(Units& units) const {
    // Fisher-Yates. std::shuffle's result differs between standard libraries, which would make tests unportable.
    for (std::size_t i = units.size(); i > 1; --i) {
        const std::size_t j = static_cast<std::size_t>(rng_() % i);
        std::swap(units[i - 1], units[j]);
    }
}

void PlayQueue::rebuildShuffled() {
    invalidateCycle();
    if (natural_.empty()) {
        order_.clear();
        pos_.reset();
        return;
    }
    auto flatten = [](const Units& units, std::vector<QueueItem>& out) {
        for (const auto& unit : units) {
            out.insert(out.end(), unit.begin(), unit.end());
        }
    };
    if (!pos_) {
        Units units = splitUnits(natural_);
        shuffleUnits(units);
        order_.clear();
        flatten(units, order_);
        return;
    }
    const std::uint64_t currentUid = order_[*pos_].uid;
    const std::size_t index = findUid(natural_, currentUid).value_or(0);
    const std::size_t begin = unitBegin(natural_, index);
    const std::size_t end = unitEnd(natural_, index);

    // Before and after are split apart so that two runs of the same unit never merge across the current unit.
    Units rest = splitUnits(std::vector<QueueItem>(natural_.begin(), natural_.begin() + static_cast<std::ptrdiff_t>(begin)));
    Units after = splitUnits(std::vector<QueueItem>(natural_.begin() + static_cast<std::ptrdiff_t>(end), natural_.end()));
    rest.insert(rest.end(), std::make_move_iterator(after.begin()), std::make_move_iterator(after.end()));
    shuffleUnits(rest);

    order_.assign(natural_.begin() + static_cast<std::ptrdiff_t>(begin), natural_.begin() + static_cast<std::ptrdiff_t>(end));
    flatten(rest, order_);
    pos_ = index - begin;
}

const std::vector<QueueItem>& PlayQueue::nextCycle() const {
    if (!cycleValid_) {
        Units units = splitUnits(natural_);
        shuffleUnits(units);
        // A lap must not open with the unit that just closed the last one.
        if (units.size() > 1 && !order_.empty()) {
            const QueueItem& last = order_.back();
            const QueueItem& first = units[0].front();
            if (first.uid == last.uid || (first.unit != 0 && first.unit == last.unit)) {
                std::swap(units[0], units[1]);
            }
        }
        cycle_.clear();
        for (const auto& unit : units) {
            cycle_.insert(cycle_.end(), unit.begin(), unit.end());
        }
        cycleValid_ = true;
    }
    return cycle_;
}

// ------------------------------------------------------------------ building

void PlayQueue::reset(std::vector<QueueItem> items, std::size_t start) {
    natural_ = items;
    order_ = std::move(items);
    pos_ = order_.empty() ? std::nullopt : std::optional<std::size_t>(std::min(start, order_.size() - 1));
    invalidateCycle();
    if (shuffle_) {
        rebuildShuffled();
    }
}

void PlayQueue::playNext(const std::vector<QueueItem>& items) {
    if (items.empty()) {
        return;
    }
    if (!pos_) {
        append(items);
        return;
    }
    const std::uint64_t currentUid = order_[*pos_].uid;
    const std::size_t orderAt = unitEnd(order_, *pos_);
    order_.insert(order_.begin() + static_cast<std::ptrdiff_t>(orderAt), items.begin(), items.end());
    if (shuffle_) {
        const std::size_t naturalAt = unitEnd(natural_, findUid(natural_, currentUid).value_or(0));
        natural_.insert(natural_.begin() + static_cast<std::ptrdiff_t>(naturalAt), items.begin(), items.end());
    } else {
        natural_ = order_;
    }
    invalidateCycle();
}

void PlayQueue::append(const std::vector<QueueItem>& items) {
    order_.insert(order_.end(), items.begin(), items.end());
    natural_.insert(natural_.end(), items.begin(), items.end());
    invalidateCycle();
}

bool PlayQueue::remove(std::uint64_t uid) {
    const auto index = findUid(order_, uid);
    if (!index || (pos_ && *index == *pos_)) {
        return false;
    }
    order_.erase(order_.begin() + static_cast<std::ptrdiff_t>(*index));
    eraseUid(natural_, uid);
    if (pos_ && *index < *pos_) {
        --*pos_;
    }
    invalidateCycle();
    return true;
}

bool PlayQueue::moveUpcoming(std::uint64_t uid, std::size_t toPlayIndex) {
    const auto index = findUid(order_, uid);
    if (!index || !pos_ || *index <= *pos_) {
        return false;
    }
    const std::size_t target = std::clamp(toPlayIndex, *pos_ + 1, order_.size() - 1);
    const QueueItem item = order_[*index];
    order_.erase(order_.begin() + static_cast<std::ptrdiff_t>(*index));
    order_.insert(order_.begin() + static_cast<std::ptrdiff_t>(target), item);
    if (!shuffle_) {
        natural_ = order_;
    }
    invalidateCycle();
    return true;
}

bool PlayQueue::moveUpcomingBlock(std::uint64_t firstUid, std::size_t count, std::size_t before) {
    const auto index = findUid(order_, firstUid);
    if (!index || !pos_ || *index <= *pos_ || count == 0 || *index + count > order_.size()) {
        return false;
    }
    std::size_t target = std::clamp(before, *pos_ + 1, order_.size());
    if (target >= *index && target <= *index + count) {
        return false;  // in front of itself or right after itself: it stays where it is
    }
    const auto first = order_.begin() + static_cast<std::ptrdiff_t>(*index);
    std::vector<QueueItem> block(first, first + static_cast<std::ptrdiff_t>(count));
    order_.erase(first, first + static_cast<std::ptrdiff_t>(count));
    if (target > *index) {
        target -= count;  // the items in front of the target moved up by the block's length
    }
    order_.insert(order_.begin() + static_cast<std::ptrdiff_t>(target), block.begin(), block.end());
    if (!shuffle_) {
        natural_ = order_;
    }
    invalidateCycle();
    return true;
}

void PlayQueue::clearUpcoming() {
    if (!pos_ || *pos_ + 1 >= order_.size()) {
        return;
    }
    std::unordered_set<std::uint64_t> gone;
    for (std::size_t i = *pos_ + 1; i < order_.size(); ++i) {
        gone.insert(order_[i].uid);
    }
    order_.resize(*pos_ + 1);
    std::erase_if(natural_, [&](const QueueItem& item) { return gone.contains(item.uid); });
    invalidateCycle();
}

void PlayQueue::clear() {
    natural_.clear();
    order_.clear();
    pos_.reset();
    invalidateCycle();
}

// ------------------------------------------------------------------ modes

void PlayQueue::setShuffle(bool on) {
    if (on == shuffle_) {
        return;
    }
    shuffle_ = on;
    if (on) {
        rebuildShuffled();
        return;
    }
    invalidateCycle();
    if (pos_) {
        pos_ = findUid(natural_, order_[*pos_].uid);
    }
    order_ = natural_;
}

void PlayQueue::setRepeat(RepeatMode mode) { repeat_ = mode; }

// ------------------------------------------------------------------ reading and moving

std::optional<QueueItem> PlayQueue::current() const {
    if (!pos_) {
        return std::nullopt;
    }
    return order_[*pos_];
}

std::optional<std::size_t> PlayQueue::indexOf(std::uint64_t uid) const { return findUid(order_, uid); }

bool PlayQueue::jumpTo(std::uint64_t uid) {
    const auto index = findUid(order_, uid);
    if (!index) {
        return false;
    }
    pos_ = index;
    return true;
}

std::optional<QueueItem> PlayQueue::peekNext() const {
    if (!pos_) {
        return std::nullopt;
    }
    if (repeat_ == RepeatMode::One) {
        return order_[*pos_];
    }
    if (*pos_ + 1 < order_.size()) {
        return order_[*pos_ + 1];
    }
    if (repeat_ == RepeatMode::All) {
        return shuffle_ ? nextCycle().front() : order_.front();
    }
    return std::nullopt;
}

std::optional<QueueItem> PlayQueue::advance(bool automatic) {
    if (!pos_) {
        return std::nullopt;
    }
    if (automatic && repeat_ == RepeatMode::One) {
        return order_[*pos_];
    }
    if (*pos_ + 1 < order_.size()) {
        ++*pos_;
        return order_[*pos_];
    }
    if (repeat_ != RepeatMode::Off) {  // a lap is over: start again (shuffled again when shuffle is on)
        if (shuffle_) {
            order_ = nextCycle();
        }
        pos_ = 0;
        invalidateCycle();
        return order_.front();
    }
    return std::nullopt;
}

std::optional<QueueItem> PlayQueue::previous() {
    if (!pos_ || *pos_ == 0) {
        return std::nullopt;
    }
    --*pos_;
    return order_[*pos_];
}

}  // namespace mp::core::playback
