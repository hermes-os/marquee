#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTest>

#include <memory>

#include "story/BranchingFilm.hpp"
#include "story/StoryEngine.hpp"
#include "story/StorySession.hpp"

using story::BranchingFilm;
using story::Bookmark;
using story::Moment;
using story::StoryEngine;

namespace
{
// The reference player's segment sequences for these paths. Each was taken
// from the reference web player itself (BandersnatchInteractive's scripts.js
// run headless over the same data, picking the same choices); the engine
// must reproduce them exactly.
const QString kDefaultsPrefix = QStringLiteral(
    "1A 1E 1H 8A 1HA 1Qtt 2B 1R 3B SS13 3Ax 3C 3J 3R 3U 3X 8B SS15 3Xxa 3Vfs 3Y SS17 3Vx 3Z 3AH "
    "4C2");
const QString kDefaultsAfterFourC2 = QStringLiteral(
    "7A 7B 7C 7D 7L SS51 R4 3M 3N 8L SS20 3Nx 3Q 3S ZHw6 3AC2 5A 5H 5V 5QA 5UA 5AD 5AF 8Q SS52 Z7c "
    "5VA 5Mp 8K S37A R2 3AD3 8J 8JA SS57 R6 3AF1 6A");

struct Played
{
    QStringList sequence;
    QString finished;
    QJsonObject state;
};

/// Plays the story from its first segment the way a viewer who answers only
/// the listed choice points does: every other choice point times out on its
/// default. A pick is keyed "<segment>/<moment index>" and is made when the
/// choice point's labels come on screen.
[[nodiscard]] Played play(const std::shared_ptr<const BranchingFilm> &film,
                          QList<QPair<QString, int>> picks,
                          std::optional<Bookmark> from = std::nullopt,
                          int maxSegments = 300)
{
    StoryEngine engine(film);
    engine.start(from);
    qint64 position = engine.segment().startMs;
    Played played;
    played.finished = QStringLiteral("running");
    QSet<QString> answered;
    for (int guard = 0; guard < 100000; ++guard) {
        const story::Segment &segment = engine.segment();
        if (const Moment *choice = engine.choicePoint(); choice != nullptr && engine.choiceShown()) {
            const QString key = segment.id + u'/'
                + QString::number(choice - segment.moments.constData());
            const QString visit = key + u'#' + QString::number(engine.history().size());
            if (!answered.contains(visit)) {
                answered.insert(visit);
                for (qsizetype index = 0; index < picks.size(); ++index) {
                    if (picks.at(index).first != key) {
                        continue;
                    }
                    const int pick = picks.takeAt(index).second;
                    StoryEngine::Step step;
                    if (choice->kind == Moment::Kind::Code) {
                        engine.enterCode(pick == 0 ? choice->code : QStringLiteral("11111"), &step);
                    } else {
                        engine.choose(pick, &step);
                    }
                    if (step.seekToMs) {
                        position = *step.seekToMs;
                        engine.advance(position);
                    }
                    break;
                }
                continue;
            }
        }
        if (engine.history().size() > maxSegments) {
            played.finished = QStringLiteral("maxSegments");
            break;
        }
        if (position >= film->fileDurationMs()) {
            played.finished = QStringLiteral("endOfFile");
            break;
        }
        // On to the next thing that can happen: a moment's edge, a choice
        // point's labels appearing, or the end of the segment.
        qint64 next = segment.endMs.value_or(film->fileDurationMs());
        for (const Moment &moment : segment.moments) {
            for (const qint64 edge : {moment.startMs, moment.endMs, moment.displayMs}) {
                if (edge > position && edge < next) {
                    next = edge;
                }
            }
        }
        position = next;
        StoryEngine::Step step = engine.advance(position);
        if (!step.exit && step.seekToMs) {
            position = *step.seekToMs;
            step = engine.advance(position);
        }
        if (step.exit) {
            played.finished = QStringLiteral("exitToPostPlay");
            break;
        }
    }
    played.sequence = engine.history();
    played.state = engine.state();
    return played;
}

[[nodiscard]] QStringList words(const QString &text)
{
    return text.split(u' ', Qt::SkipEmptyParts);
}

[[nodiscard]] QStringList labelsOf(const Moment *moment)
{
    QStringList labels;
    if (moment != nullptr) {
        for (const story::Choice &choice : moment->choices) {
            labels.push_back(choice.label);
        }
    }
    return labels;
}

/// Advances the engine to the first choice point of its segment and returns
/// it with its labels on screen.
const Moment *runToChoicePoint(StoryEngine &engine)
{
    for (const Moment &moment : engine.segment().moments) {
        if (moment.isChoicePoint()) {
            engine.advance(moment.displayMs);
            return engine.choicePoint();
        }
    }
    return nullptr;
}
} // namespace

class StoryEngineTest final : public QObject
{
    Q_OBJECT

private:
    std::shared_ptr<const BranchingFilm> m_film;

private slots:
    void initTestCase()
    {
        m_film = BranchingFilm::bandersnatch();
        QVERIFY2(m_film != nullptr, "the shipped Bandersnatch map must load and validate");
    }

    void theShippedMapTilesTheMasterFile()
    {
        QCOMPARE(m_film->segmentIds().size(), 250);
        QCOMPARE(m_film->initialSegment(), QStringLiteral("1A"));
        QCOMPARE(m_film->fileDurationMs(), qint64{18734240});
        QCOMPARE(m_film->segmentAt(0)->id, QStringLiteral("1A"));
        QCOMPARE(m_film->segmentAt(153519)->id, QStringLiteral("1A"));
        QCOMPARE(m_film->segmentAt(153520)->id, QStringLiteral("1E"));
        QCOMPARE(m_film->segmentAt(18734000)->id, QStringLiteral("IDNT"));
        const story::Segment *first = m_film->segment(QStringLiteral("1A"));
        QCOMPARE(labelsOf(&first->moments.at(0)),
                 (QStringList{QStringLiteral("SUGAR PUFFS"), QStringLiteral("FROSTIES")}));
    }

    void aBrokenMapIsRefused()
    {
        QString error;
        QVERIFY(BranchingFilm::fromJson("not json", &error) == nullptr);
        QVERIFY(!error.isEmpty());

        // A choice leading to a segment the map does not have.
        const QByteArray json = R"({
            "title": "T", "match": {"titles": ["T"], "year": 2000, "durationMs": 2000},
            "nominalDurationMs": 1000, "initialSegment": "A",
            "initialState": {}, "preconditions": {}, "segmentGroups": {},
            "segments": {
              "A": {"start": 0, "end": 1000, "defaultNext": "B", "moments": [
                {"kind": "choice", "start": 100, "end": 1000, "display": 200, "hide": 900,
                 "default": 0, "choices": [{"id": "x", "label": "X", "segment": "Z"}]}]},
              "B": {"start": 1000}
            }})";
        QVERIFY(BranchingFilm::fromJson(json, &error) == nullptr);
        QVERIFY2(error.contains(QStringLiteral("Z")), qPrintable(error));
    }

    void theFilmIsKnownByTitleYearAndLength()
    {
        QVERIFY(m_film->matchesTitle(QStringLiteral("Black Mirror Bandersnatch"), 2018));
        QVERIFY(m_film->matchesTitle(QStringLiteral("Black Mirror: Bandersnatch"), 2018));
        QVERIFY(m_film->matchesTitle(QStringLiteral("Bandersnatch"), 2018));
        QVERIFY(!m_film->matchesTitle(QStringLiteral("Black Mirror Bandersnatch"), 2019));
        QVERIFY(!m_film->matchesTitle(QStringLiteral("Black Mirror Bandersnatch"), 0));
        QVERIFY(!m_film->matchesTitle(QStringLiteral("Black Mirror"), 2018));
        QVERIFY(!m_film->matchesTitle(QStringLiteral("Bandersnatch Returns"), 2018));

        // The all-segments master is 5:12:14.24; the single-path cut is 93
        // minutes, and an ordinary film anything else.
        QVERIFY(m_film->matchesDuration(18734.24));
        QVERIFY(m_film->matchesDuration(18733.0));
        QVERIFY(!m_film->matchesDuration(93 * 60.0));
        QVERIFY(!m_film->matchesDuration(18700.0));
        QVERIFY(!m_film->matchesDuration(0.0));
    }

    void preconditionsEvaluateAsTheReferencePlayerDoes()
    {
        const QJsonObject state{{QStringLiteral("a"), true},
                                {QStringLiteral("b"), false},
                                {QStringLiteral("s"), QStringLiteral("t")}};
        const auto expression = [](const char *json) {
            return QJsonDocument::fromJson(json).array();
        };
        QVERIFY(m_film->holds(QJsonValue(), state));
        QVERIFY(m_film->holds(expression(R"(["persistentState", "a"])"), state));
        QVERIFY(!m_film->holds(expression(R"(["persistentState", "b"])"), state));
        // A string state is truthy, as in JavaScript.
        QVERIFY(m_film->holds(expression(R"(["persistentState", "s"])"), state));
        QVERIFY(m_film->holds(expression(R"(["not", ["persistentState", "b"]])"), state));
        QVERIFY(!m_film->holds(
            expression(R"(["and", ["persistentState", "a"], ["persistentState", "b"]])"), state));
        QVERIFY(m_film->holds(
            expression(R"(["or", ["persistentState", "b"], ["persistentState", "a"]])"), state));
        QVERIFY(m_film->holds(expression(R"(["eql", ["persistentState", "s"], "t"])"), state));
        QVERIFY(!m_film->holds(expression(R"(["eql", ["persistentState", "s"], "f"])"), state));
        QVERIFY(m_film->holds(expression(R"(["eql", ["persistentState", "b"], false])"), state));
        // A variable the state does not have is unset, so false.
        QVERIFY(!m_film->holds(expression(R"(["persistentState", "missing"])"), state));
    }

    void theAllDefaultsPathFromOneAReachesTheCredits()
    {
        const Played played = play(m_film, {});
        const QStringList expected = words(kDefaultsPrefix + u' ' + kDefaultsAfterFourC2
                                           + QStringLiteral(" 6D 8D 0Cr4"));
        QCOMPARE(played.sequence, expected);
        QCOMPARE(played.sequence.size(), 67);
        QCOMPARE(played.finished, QStringLiteral("exitToPostPlay"));
    }

    void theNetflixPathFightsAndEndsInTheCredits()
    {
        // "Who's There?": THE NETFLIX 'N' LOGO, then FIGHT HER.
        const Played played = play(m_film, {{QStringLiteral("4C2/0"), 0},
                                            {QStringLiteral("7D/1"), 1}});
        const QStringList expected = words(
            kDefaultsPrefix
            + QStringLiteral(" 7A 7B 7C 7D 7H 7K SS51 R4 3M 3N 8L SS20 3Nx 3Q 3S ZHw6 3AC2 5A 5H 5V "
                             "5QA 5UA 5AD 5AF 8Q SS52 Z7c 5VA 5Mp 8K S37A R2 3AD3 8J 8JA SS57 R6 "
                             "3AF1 6A 6D 8D 0Cr4"));
        QCOMPARE(played.sequence, expected);
        QCOMPARE(played.finished, QStringLiteral("exitToPostPlay"));
    }

    void theWhiteBearGlyphTakesTheOtherBranch()
    {
        const Played played = play(m_film, {{QStringLiteral("4C2/0"), 1}});
        const QStringList expected = words(
            kDefaultsPrefix
            + QStringLiteral(" 5A 5H 5V 5Q 5U 5AG 5AH 8M SS52 Z7a 5VA 5Mp 8K S34A R4 3M 3N 8L SS20 "
                             "3Nx 3Q 3S ZHw6 3AC2 ZMB 5VA 5Mpc 8K S35A Z62e 7A 7B 7C 7D 7L SS56 R2 "
                             "3AD3 8J 8JA SS57 R6 3AF1 6A 6D 8D 0Cr4"));
        QCOMPARE(played.sequence, expected);
        QCOMPARE(played.finished, QStringLiteral("exitToPostPlay"));
    }

    void thePhoneCodeReachesTheToyEndingAndTheEndOfTheFile()
    {
        const Played played = play(m_film, {{QStringLiteral("6A/1"), 0}});
        const QStringList expected = words(kDefaultsPrefix + u' ' + kDefaultsAfterFourC2
                                           + QStringLiteral(" 6C 8D 0cr3 IDNT"));
        QCOMPARE(played.sequence, expected);
        // 0cr3 has no exit moment: its credits run to the end of the file.
        QCOMPARE(played.finished, QStringLiteral("endOfFile"));
    }

    void anEndingsExitToCreditsJumpsAtOnce()
    {
        const Played played = play(m_film, {{QStringLiteral("SS51/1"), 1}});
        const QStringList expected = words(
            kDefaultsPrefix + QStringLiteral(" 7A 7B 7C 7D 7L SS51 0cr2"));
        QCOMPARE(played.sequence, expected);
        QCOMPARE(played.finished, QStringLiteral("exitToPostPlay"));
    }

    void aPreconditionGatedChoiceAppearsOnlyWithItsState()
    {
        // "Talk About Mum?" YES resolves 2BChoice. Without p_cs (the viewer
        // never threw tea or shouted at Dad) it is the record shop, 2B; with
        // it, 2Bp1, which offers THROW TEA OVER COMPUTER.
        const auto afterYes = [this](const QJsonObject &state) {
            StoryEngine engine(m_film);
            engine.start(Bookmark{QStringLiteral("1Qtt"), state, 0, false});
            const Moment *talk = nullptr;
            for (const Moment &moment : engine.segment().moments) {
                if (moment.isChoicePoint()) {
                    talk = &moment;
                }
            }
            engine.advance(talk->displayMs);
            [&] { QVERIFY(engine.choose(0)); }();
            StoryEngine::Step step = engine.advance(*engine.segment().endMs);
            if (step.seekToMs) {
                engine.advance(*step.seekToMs);
            }
            QStringList offered;
            for (const Moment &moment : engine.segment().moments) {
                if (moment.isChoicePoint()) {
                    offered += labelsOf(&moment);
                }
            }
            return qMakePair(engine.segment().id, offered);
        };

        const auto without = afterYes(m_film->initialState());
        QCOMPARE(without.first, QStringLiteral("2B"));
        QVERIFY(!without.second.contains(QStringLiteral("THROW TEA OVER COMPUTER")));
        QVERIFY(without.second.contains(QStringLiteral("PHAEDRA")));

        QJsonObject shouted = m_film->initialState();
        shouted.insert(QStringLiteral("p_cs"), true);
        const auto with = afterYes(shouted);
        QCOMPARE(with.first, QStringLiteral("2Bp1"));
        QVERIFY(with.second.contains(QStringLiteral("THROW TEA OVER COMPUTER")));
        QVERIFY(!with.second.contains(QStringLiteral("PHAEDRA")));
    }

    void aContinuingChoiceNeedsNoStopAndAJumpStopsAtTheSegmentEnd()
    {
        StoryEngine engine(m_film);
        engine.start();
        const Moment *cereal = runToChoicePoint(engine);
        QVERIFY(cereal != nullptr);
        QVERIFY(engine.choiceShown());
        QCOMPARE(engine.selectedChoice(), 0);
        // SUGAR PUFFS (the default) is 1E, which follows 1A in the file: the
        // file plays straight on.
        QCOMPARE(engine.plannedNext(), QStringLiteral("1E"));
        QVERIFY(!engine.stopMs());

        // FROSTIES is 1D, an hour and a half later in the file: playback
        // stops on 1A's last frame and seeks to 1D's first.
        QVERIFY(engine.choose(1));
        QVERIFY(!engine.choiceShown());
        QCOMPARE(engine.plannedNext(), QStringLiteral("1D"));
        QCOMPARE(engine.stopMs(), std::optional<qint64>(153520));
        const StoryEngine::Step step = engine.finishSegment();
        QCOMPARE(step.seekToMs, std::optional<qint64>(5442480));
        QCOMPARE(engine.segment().id, QStringLiteral("1D"));
        QCOMPARE(engine.elapsedMs(5442480), qint64{153520});
    }

    void theDefaultIsTakenWhenTheZoneEndsWithoutAPick()
    {
        StoryEngine engine(m_film);
        engine.start();
        QVERIFY(runToChoicePoint(engine) != nullptr);
        // The labels go at uiHide, four seconds before the segment ends; the
        // default holds through the end and the file runs on into 1E.
        engine.advance(149520);
        QVERIFY(!engine.choiceShown());
        QVERIFY(!engine.choose(1));
        const StoryEngine::Step step = engine.advance(153520);
        QVERIFY(!step.seekToMs);
        QCOMPARE(engine.segment().id, QStringLiteral("1E"));
    }

    void aChoiceIsRefusedBeforeItsLabelsAreOnScreen()
    {
        StoryEngine engine(m_film);
        engine.start();
        engine.advance(135880 + 100); // the moment is live, its labels not yet up
        QVERIFY(engine.choicePoint() != nullptr);
        QVERIFY(!engine.choiceShown());
        QVERIFY(!engine.choose(1));
    }

    void aChoiceThatOnlyAnswersLeavesThePathAlone()
    {
        // 2B's first question offers only "NO" and closes long before the
        // segment ends; the record question after it still decides.
        StoryEngine engine(m_film);
        engine.start(Bookmark{QStringLiteral("2B"), m_film->initialState(), 0, false});
        const Moment *no = runToChoicePoint(engine);
        QCOMPARE(labelsOf(no), QStringList{QStringLiteral("NO")});
        QVERIFY(engine.choose(0));
        engine.advance(no->endMs);
        QVERIFY(engine.choicePoint() == nullptr);
        QCOMPARE(engine.plannedNext(), QStringLiteral("1R"));
    }

    void aBookmarkResumesTheSegmentWithItsState()
    {
        StoryEngine engine(m_film);
        engine.start();
        runToChoicePoint(engine);
        QVERIFY(engine.choose(1)); // FROSTIES
        engine.finishSegment();
        const Bookmark bookmark = engine.bookmark();
        QCOMPARE(bookmark.segmentId, QStringLiteral("1D"));
        QCOMPARE(bookmark.elapsedMs, qint64{153520});
        QVERIFY(!bookmark.finished);
        // 1A's choice point resets the story's state when it starts.
        QCOMPARE(bookmark.state.value(QStringLiteral("p_sp")), QJsonValue(true));

        // Through JSON, as the store keeps it.
        const std::optional<Bookmark> restored = Bookmark::fromJson(bookmark.toJson(), *m_film);
        QVERIFY(restored.has_value());
        QCOMPARE(*restored, bookmark);
        StoryEngine resumed(m_film);
        resumed.start(restored);
        QCOMPARE(resumed.segment().id, QStringLiteral("1D"));
        QCOMPARE(resumed.state(), bookmark.state);
        QCOMPARE(resumed.elapsedMs(resumed.segment().startMs), qint64{153520});

        // A bookmark naming no segment of the film is no bookmark.
        QVERIFY(!Bookmark::fromJson(QJsonObject{{QStringLiteral("segment"), QStringLiteral("nope")}},
                                    *m_film));
    }

    void theCreditsResetTheBookmarkButKeepTheState()
    {
        Played played = play(m_film, {{QStringLiteral("SS51/1"), 1}});
        QCOMPARE(played.sequence.last(), QStringLiteral("0cr2"));

        StoryEngine engine(m_film);
        engine.start(Bookmark{QStringLiteral("0cr2"), played.state, 0, false});
        QVERIFY(engine.finished());
        const Bookmark after = engine.bookmark();
        QVERIFY(after.finished);
        QCOMPARE(after.segmentId, QStringLiteral("1A"));
        QCOMPARE(after.elapsedMs, qint64{0});
        QCOMPARE(after.state, played.state);

        StoryEngine again(m_film);
        again.start(after);
        QCOMPARE(again.segment().id, QStringLiteral("1A"));
        QVERIFY(!again.finished());
        QCOMPARE(again.state(), played.state);
    }

    void theKeypadTakesTheCodeOrFails()
    {
        StoryEngine engine(m_film);
        engine.start(Bookmark{QStringLiteral("6A"), m_film->initialState(), 0, false});
        const Moment *phone = runToChoicePoint(engine);
        QVERIFY(phone != nullptr);
        QCOMPARE(phone->kind, Moment::Kind::Code);
        QCOMPARE(phone->code, QStringLiteral("20541"));
        QVERIFY(engine.enterCode(QStringLiteral("12345")));
        QCOMPARE(engine.plannedNext(), QStringLiteral("6D"));

        StoryEngine right(m_film);
        right.start(Bookmark{QStringLiteral("6A"), m_film->initialState(), 0, false});
        runToChoicePoint(right);
        QVERIFY(right.enterCode(QStringLiteral("20541")));
        QCOMPARE(right.plannedNext(), QStringLiteral("6C"));
    }

    void staleReportsBeforeTheSegmentAreIgnored()
    {
        StoryEngine engine(m_film);
        engine.start(Bookmark{QStringLiteral("1D"), m_film->initialState(), 0, false});
        const StoryEngine::Step step = engine.advance(1000);
        QVERIFY(!step.seekToMs && !step.exit);
        QCOMPARE(engine.segment().id, QStringLiteral("1D"));
    }

    // StorySession: the part the player screen talks to.

    void aSessionIsOnlyACandidateUntilTheLengthIsKnown()
    {
        StorySession session;
        QSignalSpy active(&session, &StorySession::activeChanged);
        QCOMPARE(session.begin(m_film, std::nullopt, 0), qint64{0});
        QVERIFY(session.candidate());
        QVERIFY(!session.active());
        session.reportPlayback(0.0, 0.0);
        QVERIFY(!session.active());
        session.reportPlayback(0.04, 18734.24);
        QVERIFY(session.active());
        QCOMPARE(active.count(), 1);
        QCOMPARE(session.segmentId(), QStringLiteral("1A"));
    }

    void theSinglePathCutPlaysAsAFilmFromItsResumePoint()
    {
        StorySession session;
        QSignalSpy seeks(&session, &StorySession::seekRequested);
        // A profile that watched 40 minutes of the 93-minute cut; the file is
        // still the cut.
        QCOMPARE(session.begin(m_film, std::nullopt, 40 * 60 * 1000), qint64{0});
        session.reportPlayback(0.04, 93 * 60.0);
        QVERIFY(!session.active());
        QVERIFY(!session.candidate());
        QCOMPARE(seeks.count(), 1);
        QCOMPARE(seeks.at(0).at(0).toDouble(), 2400.0);
        QCOMPARE(session.stopPosition(), 0.0);
        // Nothing of the story happens on its clock.
        session.reportPlayback(140.0, 93 * 60.0);
        QVERIFY(!session.choiceVisible());
    }

    void aPickPublishesTheStopBeforeTheJump()
    {
        StorySession session;
        session.begin(m_film, std::nullopt, 0);
        session.reportPlayback(0.04, 18734.24);
        session.reportPlayback(140.0, 18734.24);
        QVERIFY(session.choiceVisible());
        QCOMPARE(session.choices(),
                 (QStringList{QStringLiteral("SUGAR PUFFS"), QStringLiteral("FROSTIES")}));
        QCOMPARE(session.selectedIndex(), 0);
        QVERIFY(session.timeLeft() > 0.9);
        QCOMPARE(session.stopPosition(), 0.0);

        session.moveSelection(1);
        QCOMPARE(session.selectedIndex(), 1);
        // Moving the highlight is not a pick.
        QVERIFY(session.choiceVisible());
        QCOMPARE(session.stopPosition(), 0.0);

        QStringList order;
        connect(&session, &StorySession::stopPositionChanged, this,
                [&] { order << QStringLiteral("stop %1").arg(session.stopPosition()); });
        connect(&session, &StorySession::seekRequested, this,
                [&](double seconds) { order << QStringLiteral("seek %1").arg(seconds); });
        session.confirm();
        QVERIFY(!session.choiceVisible());
        QCOMPARE(session.takenIndex(), 1);
        QCOMPARE(session.stopPosition(), 153.52);

        // The file halts on 1A's last frame. 1D's own stop is in place before
        // the seek is asked for: the old stop lies before 1D and would halt
        // the file the moment it landed.
        session.reportPlayback(153.48, 18734.24);
        session.reportStopReached();
        QCOMPARE(session.segmentId(), QStringLiteral("1D"));
        QCOMPARE(order.size(), 3);
        QCOMPARE(order.at(0), QStringLiteral("stop 153.52"));
        QVERIFY2(order.at(1).startsWith(QStringLiteral("stop ")), qPrintable(order.join(u',')));
        QCOMPARE(order.at(2), QStringLiteral("seek 5442.48"));

        // A report from before the seek landed says nothing; the landing
        // does.
        session.reportPlayback(153.52, 18734.24);
        QCOMPARE(session.segmentId(), QStringLiteral("1D"));
        session.reportPlayback(5442.48, 18734.24);
        session.reportPlayback(5443.0, 18734.24);
        QCOMPARE(session.segmentId(), QStringLiteral("1D"));
        QVERIFY(session.elapsed() > 154.0);
    }

    void skipsStayInsideTheSegmentAndShortOfTheChoice()
    {
        StorySession session;
        session.begin(m_film, std::nullopt, 0);
        session.reportPlayback(0.04, 18734.24);
        session.reportPlayback(100.0, 18734.24);
        // Back ten seconds is ordinary inside 1A; back past its start stops
        // at its start.
        QCOMPARE(session.skipTarget(100.0, -10.0), 90.0);
        QCOMPARE(session.skipTarget(5.0, -10.0), 0.0);
        // Forward thirty from 2:00 would cross the cereal question at 2:15.88.
        QCOMPARE(session.skipTarget(120.0, 30.0), 135.88);
        // Without a story a skip is plain arithmetic.
        StorySession none;
        QCOMPARE(none.skipTarget(50.0, 30.0), 80.0);
    }

    void restartingTheStoryGoesBackToTheFirstSegment()
    {
        StorySession session;
        session.begin(m_film,
                      Bookmark{QStringLiteral("1D"), m_film->initialState(), 153520, false}, 0);
        session.reportPlayback(5442.5, 18734.24);
        QVERIFY(session.active());
        QCOMPARE(session.segmentId(), QStringLiteral("1D"));
        QSignalSpy seeks(&session, &StorySession::seekRequested);
        session.restart();
        QCOMPARE(seeks.count(), 1);
        QCOMPARE(seeks.at(0).at(0).toDouble(), 0.0);
        QCOMPARE(session.segmentId(), QStringLiteral("1A"));
        QCOMPARE(session.bookmark()->elapsedMs, qint64{0});
    }
};

QTEST_GUILESS_MAIN(StoryEngineTest)
#include "tst_story_engine.moc"
