#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>
#include <optional>

#include "story/BranchingFilm.hpp"

namespace story
{

/// Where a viewer's story stands between viewings: the segment to start again
/// at, the persistent state as that segment began, and how much of the story
/// they had watched before it. A story that reached its credits is saved at
/// the first segment with its state kept, the way Netflix resets the bookmark
/// in the credits.
struct Bookmark
{
    QString segmentId;
    QJsonObject state;
    qint64 elapsedMs{0};
    bool finished{false};

    [[nodiscard]] QJsonObject toJson() const;
    /// Null when `json` does not describe a place in `film`.
    [[nodiscard]] static std::optional<Bookmark> fromJson(const QJsonObject &json,
                                                          const BranchingFilm &film);
    bool operator==(const Bookmark &) const = default;
};

/// The rules of a branching film run against the clock of the one file it
/// plays from. Nothing here touches libmpv: the session feeds the engine the
/// file position as it plays and carries out the seeks the engine asks for,
/// so tests drive it with plain numbers.
///
/// The rules follow the reference web player (scripts.js in
/// BandersnatchInteractive) and Netflix's data:
/// - A moment is live while the file is inside its stretch and its
///   precondition holds; it applies its impression when it starts.
/// - A choice point starts with its default selected. The viewer can change
///   it only while its labels are on screen. A moment that ends before its
///   segment does forgets the selection.
/// - When a segment ends, the selected choice decides the next segment (its
///   segment, or its group resolved then), and its impression applies; with
///   no choice the segment's own group, then its default next, decide.
/// - An ending's offer (an immediate choice) jumps as soon as it is taken.
/// - A segment that continues straight on in the file needs no seek; any
///   other next segment is a seek to its start, and playback must stop at the
///   end of the current one so no frame past it shows (`stopMs`).
class StoryEngine final
{
public:
    explicit StoryEngine(std::shared_ptr<const BranchingFilm> film);

    /// What the session has to do after the engine took a position.
    struct Step
    {
        /// Seek the file here: the next segment's first frame.
        std::optional<qint64> seekToMs;
        /// The story asked to leave the player (Netflix's exit to post-play,
        /// fifteen seconds into the credits).
        bool exit{false};
    };

    /// Begins at `bookmark`'s segment, or a fresh story at the first segment.
    void start(const std::optional<Bookmark> &bookmark = std::nullopt);

    [[nodiscard]] const BranchingFilm &film() const { return *m_film; }
    [[nodiscard]] const Segment &segment() const { return *m_segment; }
    [[nodiscard]] const QJsonObject &state() const { return m_state; }

    /// The file reached `ms` by playing. Crossing the segment's end leaves it.
    Step advance(qint64 ms);
    /// Playback stopped at the segment's end (`stopMs`): leave it now.
    Step finishSegment();

    /// The choice point live at the last position, or null.
    [[nodiscard]] const Moment *choicePoint() const;
    /// Whether the choice point's labels are on screen at the last position:
    /// inside its display window and not yet answered.
    [[nodiscard]] bool choiceShown() const;
    [[nodiscard]] int selectedChoice() const;
    /// Whether the viewer has answered the live choice point.
    [[nodiscard]] bool choiceTaken() const;
    /// The viewer takes choice `index` of the live choice point. Refused
    /// (false) outside its display window. An immediate choice leaves the
    /// segment at once and returns the seek in `step`.
    bool choose(int index, Step *step = nullptr);
    /// The viewer typed `digits` on the keypad: the code takes choice 0,
    /// anything else choice 1.
    bool enterCode(const QString &digits, Step *step = nullptr);

    /// Where playback has to stop for the next segment to be a seek: the end
    /// of this segment when the segment the story goes to next does not
    /// follow it in the file. Recomputed from the state and the selection,
    /// which can change while the segment plays.
    [[nodiscard]] std::optional<qint64> stopMs() const;
    /// The segment the story would go to if this one ended now.
    [[nodiscard]] QString plannedNext() const;

    /// Story time watched in this playthrough up to `ms`.
    [[nodiscard]] qint64 elapsedMs(qint64 ms) const;
    /// The story reached its credits.
    [[nodiscard]] bool finished() const { return m_finished; }
    [[nodiscard]] Bookmark bookmark() const;
    /// Every segment entered since `start`, in order.
    [[nodiscard]] const QStringList &history() const { return m_history; }
    [[nodiscard]] qint64 lastPositionMs() const { return m_lastMs; }

private:
    struct Pending
    {
        int moment{-1};
        int choice{-1};
        bool taken{false};
    };

    void enter(const Segment *segment);
    /// The segment the story goes to from here and the state it arrives with.
    [[nodiscard]] QString resolveNext(QJsonObject *state) const;
    /// Leaves the segment at `atMs` of the file. A file that `halted` there
    /// needs a seek even to the segment that follows it.
    Step leave(qint64 atMs, bool halted = false);
    void updateMoments(qint64 ms, Step *step);
    void apply(const QJsonObject &impression);

    std::shared_ptr<const BranchingFilm> m_film;
    const Segment *m_segment{nullptr};
    QJsonObject m_state;
    QJsonObject m_entryState;
    qint64 m_entryElapsedMs{0};
    QVector<bool> m_live;
    Pending m_pending;
    qint64 m_lastMs{0};
    bool m_finished{false};
    QStringList m_history;
};

} // namespace story
