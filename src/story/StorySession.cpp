#include "story/StorySession.hpp"

#include <QtGlobal>

#include <algorithm>
#include <cmath>

#include "support/Logging.hpp"

namespace
{
// A report this close to a requested seek's target is the seek landing.
constexpr qint64 kLandingToleranceMs = 1500;
// A seek libmpv dropped is asked for again after this long.
constexpr int kLandingRetryMs = 3000;
// A skip that would land inside the last stretch of a segment stops short of
// it, so the end of the segment still plays and the jump happens there.
constexpr qint64 kSkipEndMarginMs = 1000;

[[nodiscard]] qint64 toMs(double seconds)
{
    return seconds > 0.0 ? static_cast<qint64>(std::llround(seconds * 1000.0)) : 0;
}
} // namespace

StorySession::StorySession(QObject *parent)
    : QObject(parent)
{
    m_landingTimer.setSingleShot(true);
    m_landingTimer.setInterval(kLandingRetryMs);
    connect(&m_landingTimer, &QTimer::timeout, this, &StorySession::landingTimedOut);
}

qint64 StorySession::begin(std::shared_ptr<const story::BranchingFilm> film,
                           const std::optional<story::Bookmark> &bookmark,
                           qint64 ordinaryResumeMs)
{
    end();
    if (!film) {
        return ordinaryResumeMs;
    }
    m_film = std::move(film);
    m_startBookmark = bookmark;
    m_ordinaryResumeMs = ordinaryResumeMs;
    m_candidate = true;
    m_engine = std::make_unique<story::StoryEngine>(m_film);
    m_engine->start(m_startBookmark);
    qCInfo(logPlayback) << "story: candidate" << m_film->title() << "at segment"
                        << m_engine->segment().id;
    return m_engine->segment().startMs;
}

void StorySession::end()
{
    m_landingTimer.stop();
    m_landingMs.reset();
    m_candidate = false;
    m_exitRequested = false;
    m_engine.reset();
    m_film.reset();
    m_startBookmark.reset();
    m_positionMs = 0;
    setActive(false);
    publish();
}

void StorySession::setActive(bool active)
{
    if (m_active == active) {
        return;
    }
    m_active = active;
    emit activeChanged();
}

void StorySession::reportPlayback(double positionSeconds, double durationSeconds)
{
    if (m_candidate && !m_active && durationSeconds > 0.0) {
        m_candidate = false;
        if (!m_film->matchesDuration(durationSeconds)) {
            // A film of the same name that is not the all-segments master
            // (the single-path cut) plays as an ordinary film, from where it
            // was left as one.
            qCInfo(logPlayback) << "story: a" << durationSeconds
                                << "s file is not the branching master; playing it as a film";
            const qint64 startMs = m_engine ? m_engine->segment().startMs : 0;
            m_engine.reset();
            m_film.reset();
            if (m_ordinaryResumeMs != startMs) {
                emit seekRequested(static_cast<double>(m_ordinaryResumeMs) / 1000.0);
            }
            publish();
            return;
        }
        qCInfo(logPlayback) << "story: playing" << m_film->title() << "as a branching film";
        // The file opened at the segment's first frame; until a report from
        // there arrives, earlier ones (a zero before the opening seek) say
        // nothing about the story.
        m_landingMs = m_engine->segment().startMs;
        setActive(true);
        emit bookmarkChanged();
    }
    if (!m_active || !(positionSeconds > 0.0 || m_engine->segment().startMs == 0)) {
        return;
    }
    const qint64 ms = toMs(positionSeconds);
    if (m_landingMs) {
        if (std::abs(ms - *m_landingMs) > kLandingToleranceMs) {
            return;
        }
        m_landingMs.reset();
        m_landingTimer.stop();
    }
    m_positionMs = ms;
    apply(m_engine->advance(ms));
}

void StorySession::apply(const story::StoryEngine::Step &step)
{
    const QString segmentBefore = m_segmentId;
    if (step.seekToMs) {
        seekTo(*step.seekToMs);
    }
    publish();
    if (m_segmentId != segmentBefore) {
        emit bookmarkChanged();
    }
    if (step.exit && !m_exitRequested) {
        m_exitRequested = true;
        emit exitRequested();
    }
}

void StorySession::seekTo(qint64 ms)
{
    m_landingMs = ms;
    m_positionMs = ms;
    m_landingTimer.start();
    // The stop that belongs to the segment the seek lands in goes first:
    // the old one may lie before the target, and the file would halt at
    // once on landing.
    publish();
    qCDebug(logPlayback) << "story: seek to" << m_engine->segment().id << "at" << ms << "ms";
    emit seekRequested(static_cast<double>(ms) / 1000.0);
}

void StorySession::landingTimedOut()
{
    if (m_landingMs && m_active) {
        qCWarning(logPlayback) << "story: the seek to" << *m_landingMs << "ms did not land; again";
        const qint64 target = *m_landingMs;
        m_landingTimer.start();
        emit seekRequested(static_cast<double>(target) / 1000.0);
    }
}

void StorySession::reportStopReached()
{
    // A halt that belongs to a segment already left (the position report at
    // the end got there first) is spent.
    if (!m_active || m_landingMs) {
        return;
    }
    apply(m_engine->finishSegment());
}

void StorySession::publish()
{
    const bool running = m_active && m_engine;

    const double stop = running && m_engine->stopMs()
        ? static_cast<double>(*m_engine->stopMs()) / 1000.0
        : 0.0;
    if (!qFuzzyCompare(1.0 + stop, 1.0 + m_stopPosition)) {
        m_stopPosition = stop;
        emit stopPositionChanged();
    }

    const QString segment = running ? m_engine->segment().id : QString();
    if (segment != m_segmentId) {
        m_segmentId = segment;
        emit segmentChanged();
    }

    const qint64 elapsedMs = running ? m_engine->elapsedMs(m_positionMs) : 0;
    if (elapsedMs / 1000 != m_elapsedMs / 1000) {
        m_elapsedMs = elapsedMs;
        emit elapsedChanged();
    } else {
        m_elapsedMs = elapsedMs;
    }

    const story::Moment *moment = running ? m_engine->choicePoint() : nullptr;
    const bool visible = running && m_engine->choiceShown();
    bool choiceChangedNow = false;
    bool selectionChangedNow = false;
    if (visible && moment != m_shownMoment) {
        // A new choice point: its labels stay with the overlay until the
        // next one, so the overlay can fade out on the one just taken.
        m_shownMoment = moment;
        m_choices.clear();
        for (const story::Choice &choice : moment->choices) {
            m_choices.push_back(choice.label);
        }
        m_question = moment->question;
        m_keypad = moment->kind == story::Moment::Kind::Code;
        m_codeLength = static_cast<int>(moment->code.size());
        m_typedDigits.clear();
        // The remote starts on the default, which is also what the timer
        // takes if nothing is chosen; the keypad starts on its first key.
        m_focusIndex = m_keypad ? 0 : moment->defaultIndex;
        m_takenIndex = -1;
        choiceChangedNow = true;
        selectionChangedNow = true;
    }
    if (!running && m_shownMoment != nullptr) {
        m_shownMoment = nullptr;
        m_choices.clear();
        m_question.clear();
        m_keypad = false;
        m_codeLength = 0;
        m_typedDigits.clear();
        m_takenIndex = -1;
        choiceChangedNow = true;
        selectionChangedNow = true;
    }
    if (visible != m_choiceVisible) {
        m_choiceVisible = visible;
        choiceChangedNow = true;
    }
    const int selected = running && moment != nullptr && moment == m_shownMoment ? m_focusIndex : -1;
    if (selected != m_selectedIndex) {
        m_selectedIndex = selected;
        selectionChangedNow = true;
    }

    double timeLeft = 0.0;
    if (visible && moment->hideMs > moment->displayMs) {
        const qint64 left = moment->hideMs - m_engine->lastPositionMs();
        timeLeft = std::clamp(static_cast<double>(left)
                                  / static_cast<double>(moment->hideMs - moment->displayMs),
                              0.0, 1.0);
    }
    if (choiceChangedNow) {
        emit choiceChanged();
    }
    if (selectionChangedNow) {
        emit selectionChanged();
    }
    if (!qFuzzyCompare(1.0 + timeLeft, 1.0 + m_timeLeft)) {
        m_timeLeft = timeLeft;
        emit timeLeftChanged();
    }
}

bool StorySession::active() const
{
    return m_active;
}

bool StorySession::candidate() const
{
    return m_candidate;
}

double StorySession::stopPosition() const
{
    return m_stopPosition;
}

double StorySession::elapsed() const
{
    return static_cast<double>(m_elapsedMs) / 1000.0;
}

qint64 StorySession::elapsedMs() const
{
    return m_elapsedMs;
}

bool StorySession::finished() const
{
    return m_active && m_engine && m_engine->finished();
}

bool StorySession::choiceVisible() const
{
    return m_choiceVisible;
}

QStringList StorySession::choices() const
{
    return m_choices;
}

QString StorySession::question() const
{
    return m_question;
}

bool StorySession::keypad() const
{
    return m_keypad;
}

int StorySession::selectedIndex() const
{
    return m_selectedIndex;
}

QString StorySession::typedDigits() const
{
    return m_typedDigits;
}

int StorySession::codeLength() const
{
    return m_codeLength;
}

double StorySession::timeLeft() const
{
    return m_timeLeft;
}

int StorySession::takenIndex() const
{
    return m_takenIndex;
}

QString StorySession::segmentId() const
{
    return m_segmentId;
}

std::optional<story::Bookmark> StorySession::bookmark() const
{
    if (!m_active || !m_engine) {
        return std::nullopt;
    }
    return m_engine->bookmark();
}

const story::BranchingFilm *StorySession::film() const
{
    return m_film.get();
}

void StorySession::moveSelection(int delta)
{
    if (!m_choiceVisible || delta == 0) {
        return;
    }
    const int last = m_keypad ? 9 : static_cast<int>(m_choices.size()) - 1;
    highlight(std::clamp(m_focusIndex + (delta > 0 ? 1 : -1), 0, last));
}

void StorySession::highlight(int index)
{
    // Moving the highlight is not taking the choice: with no pick the
    // default is still what the timer takes.
    const int last = m_keypad ? 9 : static_cast<int>(m_choices.size()) - 1;
    if (!m_choiceVisible || index < 0 || index > last || index == m_focusIndex) {
        return;
    }
    m_focusIndex = index;
    m_selectedIndex = index;
    emit selectionChanged();
}

void StorySession::confirm()
{
    if (!m_choiceVisible) {
        return;
    }
    if (m_keypad) {
        typeDigit(m_focusIndex);
        return;
    }
    choose(m_focusIndex);
}

void StorySession::choose(int index)
{
    if (!m_choiceVisible || m_keypad) {
        return;
    }
    story::StoryEngine::Step step;
    if (!m_engine->choose(index, &step)) {
        return;
    }
    m_takenIndex = index;
    emit selectionChanged();
    apply(step);
}

void StorySession::typeDigit(int digit)
{
    if (!m_choiceVisible || !m_keypad || digit < 0 || digit > 9) {
        return;
    }
    m_typedDigits.append(QChar(u'0' + digit));
    emit selectionChanged();
    if (m_typedDigits.size() < m_codeLength) {
        return;
    }
    story::StoryEngine::Step step;
    const QString typed = m_typedDigits;
    if (m_engine->enterCode(typed, &step)) {
        m_takenIndex = typed == m_engine->choicePoint()->code ? 0 : 1;
        emit selectionChanged();
        apply(step);
    }
}

double StorySession::skipTarget(double positionSeconds, double seconds) const
{
    if (!m_active || !m_engine) {
        return std::max(0.0, positionSeconds + seconds);
    }
    const story::Segment &segment = m_engine->segment();
    const qint64 now = toMs(positionSeconds);
    qint64 target = now + static_cast<qint64>(std::llround(seconds * 1000.0));
    qint64 ceiling = segment.endMs ? *segment.endMs - kSkipEndMarginMs : target;
    // A skip forward stops where the next choice point starts, so the
    // viewer never jumps over a question.
    for (const story::Moment &moment : segment.moments) {
        if (moment.isChoicePoint() && moment.startMs > now) {
            ceiling = std::min(ceiling, moment.startMs);
        }
    }
    target = std::clamp(target, segment.startMs, std::max(segment.startMs, ceiling));
    if (seconds > 0.0 && target < now) {
        target = now;
    }
    return static_cast<double>(target) / 1000.0;
}

void StorySession::restart()
{
    if (!m_active || !m_engine) {
        return;
    }
    m_exitRequested = false;
    m_engine->start(std::nullopt);
    qCInfo(logPlayback) << "story: started over";
    seekTo(m_engine->segment().startMs);
    emit bookmarkChanged();
}
