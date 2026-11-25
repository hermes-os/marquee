#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <memory>
#include <optional>

#include "story/StoryEngine.hpp"

/// The choose-your-path side of one playback session. PlayerController owns
/// it; the player screen feeds it the clock the file reports, carries out the
/// seeks it asks for, stops the file where `stopPosition` says, and draws the
/// choice point it describes. Every rule lives in `story::StoryEngine`.
///
/// A session opened for a title that could be a branching film (`begin`) is
/// only a candidate until libmpv reports the file's length: the all-segments
/// master runs 5:12:14, and anything else of that name (a single-path cut)
/// plays as an ordinary film from where it was left.
class StorySession final : public QObject
{
    Q_OBJECT

    /// The story is running: the file is the branching master.
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)
    /// Where the file has to stop (seconds), 0 for nowhere: the end of a
    /// segment the story does not continue straight on from.
    Q_PROPERTY(double stopPosition READ stopPosition NOTIFY stopPositionChanged)
    /// Story time watched in this playthrough, which the HUD's clock shows
    /// in place of the file's five hours.
    Q_PROPERTY(double elapsed READ elapsed NOTIFY elapsedChanged)

    /// A choice point is on screen: its labels, the selected one, and the
    /// share of its time left (1 when it appears, 0 when the default is
    /// taken). `keypad` is the phone's number pad instead of labels.
    Q_PROPERTY(bool choiceVisible READ choiceVisible NOTIFY choiceChanged)
    Q_PROPERTY(QStringList choices READ choices NOTIFY choiceChanged)
    Q_PROPERTY(QString question READ question NOTIFY choiceChanged)
    Q_PROPERTY(bool keypad READ keypad NOTIFY choiceChanged)
    Q_PROPERTY(int selectedIndex READ selectedIndex NOTIFY selectionChanged)
    Q_PROPERTY(QString typedDigits READ typedDigits NOTIFY selectionChanged)
    Q_PROPERTY(int codeLength READ codeLength NOTIFY choiceChanged)
    Q_PROPERTY(double timeLeft READ timeLeft NOTIFY timeLeftChanged)
    /// The choice the viewer took, -1 until they take one; the overlay keeps
    /// it lit while it fades.
    Q_PROPERTY(int takenIndex READ takenIndex NOTIFY selectionChanged)
    /// The segment playing, for diagnostics and tests.
    Q_PROPERTY(QString segmentId READ segmentId NOTIFY segmentChanged)

public:
    explicit StorySession(QObject *parent = nullptr);

    /// Opens a session for `film`, resumed at `bookmark` or started fresh.
    /// Returns where the file should open (ms): the bookmark's segment start,
    /// or the beginning. `ordinaryResumeMs` is where the title would resume
    /// as an ordinary film, should the file turn out not to be the master.
    qint64 begin(std::shared_ptr<const story::BranchingFilm> film,
                 const std::optional<story::Bookmark> &bookmark,
                 qint64 ordinaryResumeMs);
    /// Ends the session: no story, nothing to stop at.
    void end();

    /// The file's clock as libmpv reports it. The first report with a length
    /// decides whether the story runs.
    void reportPlayback(double positionSeconds, double durationSeconds);

    [[nodiscard]] bool active() const;
    [[nodiscard]] bool candidate() const;
    [[nodiscard]] double stopPosition() const;
    [[nodiscard]] double elapsed() const;
    [[nodiscard]] qint64 elapsedMs() const;
    [[nodiscard]] bool finished() const;
    [[nodiscard]] bool choiceVisible() const;
    [[nodiscard]] QStringList choices() const;
    [[nodiscard]] QString question() const;
    [[nodiscard]] bool keypad() const;
    [[nodiscard]] int selectedIndex() const;
    [[nodiscard]] QString typedDigits() const;
    [[nodiscard]] int codeLength() const;
    [[nodiscard]] double timeLeft() const;
    [[nodiscard]] int takenIndex() const;
    [[nodiscard]] QString segmentId() const;
    [[nodiscard]] std::optional<story::Bookmark> bookmark() const;
    [[nodiscard]] const story::BranchingFilm *film() const;

    /// The remote's Left and Right on the choice point (or the keypad).
    Q_INVOKABLE void moveSelection(int delta);
    /// The pointer over a choice.
    Q_INVOKABLE void highlight(int index);
    /// Enter on the selected choice, or on the selected digit of the keypad.
    Q_INVOKABLE void confirm();
    /// A click on a choice.
    Q_INVOKABLE void choose(int index);
    /// A digit key, or a click on the keypad.
    Q_INVOKABLE void typeDigit(int digit);
    /// The file stopped at `stopPosition`.
    Q_INVOKABLE void reportStopReached();
    /// Where a skip of `seconds` from `positionSeconds` lands: inside the
    /// segment playing, and never past the choice point ahead of it, as the
    /// reference player's segment jumps do. A branching film is a set of
    /// paths, not a timeline, so no skip crosses into another segment.
    [[nodiscard]] Q_INVOKABLE double skipTarget(double positionSeconds, double seconds) const;
    /// Starts the story over from its first segment with a fresh state.
    Q_INVOKABLE void restart();

signals:
    void activeChanged();
    void stopPositionChanged();
    void elapsedChanged();
    void choiceChanged();
    void selectionChanged();
    void timeLeftChanged();
    void segmentChanged();
    /// Seek the file to `seconds`. `stopPosition` is already the one that
    /// belongs there, so the file never runs past it on the way.
    void seekRequested(double seconds);
    /// The story asked to leave the player: its credits have run.
    void exitRequested();
    /// The bookmark changed (a new segment, a restart, the credits).
    void bookmarkChanged();

private:
    void apply(const story::StoryEngine::Step &step);
    void seekTo(qint64 ms);
    void publish();
    void landingTimedOut();
    void setActive(bool active);

    std::shared_ptr<const story::BranchingFilm> m_film;
    std::unique_ptr<story::StoryEngine> m_engine;
    std::optional<story::Bookmark> m_startBookmark;
    qint64 m_ordinaryResumeMs{0};
    bool m_candidate{false};
    bool m_active{false};
    bool m_exitRequested{false};
    // A seek is in flight: reports from before it describe the segment left
    // behind, so they are ignored until one lands near the target.
    std::optional<qint64> m_landingMs;
    QTimer m_landingTimer;
    qint64 m_positionMs{0};

    // What the screen was last told, so each signal fires on a change only.
    double m_stopPosition{0.0};
    qint64 m_elapsedMs{0};
    bool m_choiceVisible{false};
    QStringList m_choices;
    QString m_question;
    bool m_keypad{false};
    int m_codeLength{0};
    int m_selectedIndex{-1};
    int m_takenIndex{-1};
    QString m_typedDigits;
    // Where the remote is on the choice point: a choice, or a keypad digit.
    int m_focusIndex{0};
    double m_timeLeft{0.0};
    QString m_segmentId;
    const story::Moment *m_shownMoment{nullptr};
};
