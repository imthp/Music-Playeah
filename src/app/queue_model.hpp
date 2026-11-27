#pragma once

#include <QAbstractListModel>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <cstdint>
#include <vector>

namespace mp::app {

// The "Up next" rows of the queue panel: every queued track after the one that is playing, in play order. A real list
// model, so the ListView in the panel creates rows only for what is on screen (a play-all of thousands of tracks costs a
// screenful), and each change reaches it as the smallest insert / remove / move so the scroll position stays put.
// Owned by Player, which calls setRows() whenever the queue or the playing track changes.
// Grouping (D60): two or more neighbouring rows of the same recording (work + album) form a group, shown under a work
// heading like the album page. Groups follow the order, so a movement dragged away simply stops being in its group.
class QueueModel : public QAbstractListModel {
    Q_OBJECT
    QML_ANONYMOUS

public:
    enum Role {
        TrackRole = Qt::UserRole + 1,
        UidRole,
        GroupStartRole,  // first row of a group: the heading goes above it
        GroupEndRole,    // last row of a group
        InGroupRole,     // part of a group (shown as a numbered movement)
        GroupSizeRole,   // rows in the group (on every row of it)
        GroupMsRole,     // their total duration
        GroupPosRole,    // 1-based place in the group (numbers movements whose files have no movement number)
    };

    struct Row {
        std::uint64_t uid = 0;
        QVariantMap track;  // the map the queue was filled with (title, artist, albumArtHash, durationMs, ...)
    };

    explicit QueueModel(QObject* parent = nullptr) : QAbstractListModel(parent) {}

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // Replaces the rows. Rows are compared by uid; an unchanged list sends nothing.
    void setRows(std::vector<Row> rows);

private:
    struct Group {
        bool start = false;
        bool end = false;
        int size = 1;  // 1 = not in a group
        qint64 ms = 0;
        int pos = 0;
        bool operator==(const Group&) const = default;
    };
    static std::vector<Group> groupsOf(const std::vector<Row>& rows);
    std::vector<Row> rows_;
    std::vector<Group> groups_;
};

}  // namespace mp::app
