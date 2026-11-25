#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>
#include <optional>

namespace story
{

/// One way out of a choice point. A choice names the segment it leads to, or a
/// segment group whose preconditions pick the segment when the choice is
/// taken, or neither (a choice that only answers, such as Bandersnatch's
/// mid-scene "NO"), in which case the story goes where the segment would go
/// on its own.
struct Choice
{
    QString id;
    QString label;
    QString segmentId;
    QString groupId;
    /// The persistent variables taking this choice sets.
    QJsonObject impression;
    /// "Exit to credits" on an ending.
    bool credits{false};
};

/// Something that happens while a stretch of a segment plays: a choice point,
/// a phone keypad, a change to the story's state, or the end of the story.
struct Moment
{
    enum class Kind
    {
        Choice,
        Code,
        Impression,
        Exit,
    };

    Kind kind{Kind::Impression};
    /// The stretch of the file the moment is live for, [start, end).
    qint64 startMs{0};
    qint64 endMs{0};
    /// When a choice point's labels and timer are on screen, [display, hide).
    /// A choice is taken by the viewer only then; with no pick the default
    /// holds when the moment ends.
    qint64 displayMs{0};
    qint64 hideMs{0};
    int defaultIndex{0};
    /// An ending's offer jumps as soon as it is taken; every other choice
    /// plays its segment out first.
    bool immediate{false};
    QString question;
    /// The digits the keypad accepts (choice 0); anything else is choice 1.
    QString code;
    /// Undefined when the moment always happens.
    QJsonValue precondition;
    /// The persistent variables the moment sets when it starts.
    QJsonObject impression;
    QVector<Choice> choices;

    [[nodiscard]] bool isChoicePoint() const { return kind == Kind::Choice || kind == Kind::Code; }
};

/// A stretch of the all-segments master file.
struct Segment
{
    QString id;
    qint64 startMs{0};
    /// The last segment of the file has no end of its own; it runs to the end
    /// of the file.
    std::optional<qint64> endMs;
    QString defaultNext;
    bool credits{false};
    bool storyEnd{false};
    QVector<Moment> moments;
};

/// A choose-your-path film played from one file: its segments on that file's
/// timeline, the moments inside them, and the rules (preconditions, segment
/// groups, persistent state) that decide where each choice leads. Immutable
/// once loaded, so one instance serves every session.
class BranchingFilm final
{
public:
    /// Reads a map in the format `scripts/bandersnatch-map.py` writes. Returns
    /// null with `error` set when the map is malformed or names a segment,
    /// group or precondition it does not define.
    [[nodiscard]] static std::shared_ptr<const BranchingFilm> fromJson(const QByteArray &json,
                                                                       QString *error = nullptr);

    /// Black Mirror: Bandersnatch, the map shipped with the application.
    /// Loaded on first use; null (with a warning) if the resource is broken.
    [[nodiscard]] static std::shared_ptr<const BranchingFilm> bandersnatch();

    /// Whether a library title could be this film: its title, folded to
    /// letters and digits, is one the map lists, and its year matches. The
    /// file's length decides the rest (`matchesDuration`).
    [[nodiscard]] bool matchesTitle(const QString &title, int year) const;
    /// Whether a file of `seconds` is the master the map's times are measured
    /// on. A single-path cut of the same film is far shorter.
    [[nodiscard]] bool matchesDuration(double seconds) const;

    [[nodiscard]] QString title() const { return m_title; }
    [[nodiscard]] QString initialSegment() const { return m_initialSegment; }
    [[nodiscard]] const QJsonObject &initialState() const { return m_initialState; }
    /// What a typical path through the story runs to, which watch history
    /// records as the film's length in place of the file's.
    [[nodiscard]] qint64 nominalDurationMs() const { return m_nominalDurationMs; }
    [[nodiscard]] qint64 fileDurationMs() const { return m_fileDurationMs; }

    [[nodiscard]] const Segment *segment(const QString &id) const;
    /// The segment playing at `ms` of the file.
    [[nodiscard]] const Segment *segmentAt(qint64 ms) const;
    [[nodiscard]] QStringList segmentIds() const;

    /// Evaluates a precondition expression against `state`, with the
    /// reference player's JavaScript truthiness. A named precondition the map
    /// does not define holds, as it does there.
    [[nodiscard]] bool holds(const QJsonValue &expression, const QJsonObject &state) const;
    [[nodiscard]] bool namedPreconditionHolds(const QString &id, const QJsonObject &state) const;

    /// The segment a group resolves to under `state`: its first entry whose
    /// precondition holds, empty when none does.
    [[nodiscard]] QString resolveGroup(const QString &groupId, const QJsonObject &state) const;
    [[nodiscard]] bool hasGroup(const QString &groupId) const;

private:
    BranchingFilm() = default;
    [[nodiscard]] QString validate() const;

    QString m_title;
    QStringList m_matchKeys;
    int m_year{0};
    qint64 m_fileDurationMs{0};
    qint64 m_nominalDurationMs{0};
    QString m_initialSegment;
    QJsonObject m_initialState;
    QHash<QString, QJsonValue> m_preconditions;
    QHash<QString, QJsonArray> m_groups;
    QHash<QString, Segment> m_segments;
    /// Segment ids in file order, for `segmentAt`.
    QStringList m_order;
};

/// Folds a title to lower-case letters and digits, so "Black Mirror:
/// Bandersnatch" and "Black Mirror Bandersnatch" compare equal.
[[nodiscard]] QString foldTitle(const QString &title);

} // namespace story
