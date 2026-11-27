#include "queue_model.hpp"

#include <QHash>

#include <iterator>

#include "core/playback/list_diff.hpp"

namespace mp::app {

using core::playback::diffLists;
using core::playback::ListEdit;

int QueueModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant QueueModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 || static_cast<std::size_t>(index.row()) >= rows_.size()) {
        return {};
    }
    const Row& row = rows_[static_cast<std::size_t>(index.row())];
    switch (role) {
        case TrackRole:
            return row.track;
        case UidRole:
            return static_cast<qulonglong>(row.uid);
        case GroupStartRole:
            return groups_[static_cast<std::size_t>(index.row())].start;
        case GroupEndRole:
            return groups_[static_cast<std::size_t>(index.row())].end;
        case InGroupRole:
            return groups_[static_cast<std::size_t>(index.row())].size > 1;
        case GroupSizeRole:
            return groups_[static_cast<std::size_t>(index.row())].size;
        case GroupMsRole:
            return groups_[static_cast<std::size_t>(index.row())].ms;
        case GroupPosRole:
            return groups_[static_cast<std::size_t>(index.row())].pos;
        default:
            return {};
    }
}

QHash<int, QByteArray> QueueModel::roleNames() const {
    return {{TrackRole, "track"},         {UidRole, "uid"},           {GroupStartRole, "groupStart"}, {GroupEndRole, "groupEnd"},
            {InGroupRole, "inGroup"},       {GroupSizeRole, "groupSize"}, {GroupMsRole, "groupMs"},       {GroupPosRole, "groupPos"}};
}

namespace {
// The recording a row belongs to: work + album, as the queue's shuffle units (Player.cpp unitOf); 0 = not a movement.
std::uint64_t recordingOf(const QVariantMap& track) {
    const auto workId = static_cast<std::uint64_t>(track.value(QStringLiteral("workId")).toLongLong());
    if (workId == 0) {
        return 0;
    }
    const auto albumId = static_cast<std::uint64_t>(track.value(QStringLiteral("albumId")).toLongLong());
    return (workId << 32) | (albumId & 0xFFFFFFFFu);
}
}  // namespace

std::vector<QueueModel::Group> QueueModel::groupsOf(const std::vector<Row>& rows) {
    std::vector<Group> out(rows.size());
    std::size_t i = 0;
    while (i < rows.size()) {
        const std::uint64_t key = recordingOf(rows[i].track);
        std::size_t j = i + 1;
        if (key != 0) {
            while (j < rows.size() && recordingOf(rows[j].track) == key) {
                ++j;
            }
        }
        if (j - i >= 2) {  // like the album page: a heading only for two or more movements together
            qint64 ms = 0;
            for (std::size_t k = i; k < j; ++k) {
                ms += rows[k].track.value(QStringLiteral("durationMs")).toLongLong();
            }
            for (std::size_t k = i; k < j; ++k) {
                out[k] = Group{k == i, k == j - 1, static_cast<int>(j - i), ms, static_cast<int>(k - i + 1)};
            }
        }
        i = j;
    }
    return out;
}

void QueueModel::setRows(std::vector<Row> rows) {
    std::vector<std::uint64_t> before;
    std::vector<std::uint64_t> after;
    before.reserve(rows_.size());
    after.reserve(rows.size());
    for (const Row& r : rows_) before.push_back(r.uid);
    for (const Row& r : rows) after.push_back(r.uid);

    // Grouping before the change, by uid (uids are unique in a queue): a row that stays but whose group changed (its
    // neighbour was dragged away, a sibling arrived) is announced with dataChanged after the rows have moved.
    QHash<std::uint64_t, Group> oldGroups;
    oldGroups.reserve(static_cast<qsizetype>(rows_.size()));
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        oldGroups.insert(rows_[i].uid, groups_[i]);
    }
    std::vector<Group> groups = groupsOf(rows);

    const ListEdit edit = diffLists(before, after);
    const auto at = static_cast<int>(edit.at);
    auto take = [&] {
        rows_ = std::move(rows);
        groups_ = std::move(groups);
    };
    switch (edit.kind) {
        case ListEdit::Kind::None:
            take();
            break;
        case ListEdit::Kind::Insert:
            beginInsertRows(QModelIndex(), at, at + static_cast<int>(edit.inserted) - 1);
            take();
            endInsertRows();
            break;
        case ListEdit::Kind::Remove:
            beginRemoveRows(QModelIndex(), at, at + static_cast<int>(edit.removed) - 1);
            take();
            endRemoveRows();
            break;
        case ListEdit::Kind::Move: {
            const auto to = static_cast<int>(edit.to);
            // Qt wants the row to move in front of `destinationChild`, counted before the move.
            beginMoveRows(QModelIndex(), at, at, QModelIndex(), to > at ? to + 1 : to);
            take();
            endMoveRows();
            break;
        }
        case ListEdit::Kind::Replace: {
            // Take the old rows out, then put the new ones in; the rows around them are not touched.
            beginRemoveRows(QModelIndex(), at, at + static_cast<int>(edit.removed) - 1);
            rows_.erase(rows_.begin() + at, rows_.begin() + at + static_cast<std::ptrdiff_t>(edit.removed));
            groups_.erase(groups_.begin() + at, groups_.begin() + at + static_cast<std::ptrdiff_t>(edit.removed));
            endRemoveRows();
            if (edit.inserted > 0) {
                beginInsertRows(QModelIndex(), at, at + static_cast<int>(edit.inserted) - 1);
                take();
                endInsertRows();
            } else {
                take();
            }
            break;
        }
    }

    int first = -1;
    int last = -1;
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        const auto old = oldGroups.constFind(rows_[i].uid);
        if (old != oldGroups.constEnd() && !(old.value() == groups_[i])) {
            if (first < 0) first = static_cast<int>(i);
            last = static_cast<int>(i);
        }
    }
    if (first >= 0) {
        emit dataChanged(index(first), index(last), {GroupStartRole, GroupEndRole, InGroupRole, GroupSizeRole, GroupMsRole, GroupPosRole});
    }
}

}  // namespace mp::app
