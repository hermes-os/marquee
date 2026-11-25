#include "story/StoryEngine.hpp"

#include <QJsonArray>

#include <algorithm>

namespace story
{

QJsonObject Bookmark::toJson() const
{
    QJsonObject json{{QStringLiteral("segment"), segmentId},
                     {QStringLiteral("state"), state},
                     {QStringLiteral("elapsedMs"), elapsedMs}};
    if (finished) {
        json.insert(QStringLiteral("finished"), true);
    }
    return json;
}

std::optional<Bookmark> Bookmark::fromJson(const QJsonObject &json, const BranchingFilm &film)
{
    Bookmark bookmark;
    bookmark.segmentId = json.value(QLatin1String("segment")).toString();
    if (film.segment(bookmark.segmentId) == nullptr) {
        return std::nullopt;
    }
    bookmark.state = json.value(QLatin1String("state")).toObject();
    bookmark.elapsedMs = std::max<qint64>(0, json.value(QLatin1String("elapsedMs")).toInteger());
    bookmark.finished = json.value(QLatin1String("finished")).toBool();
    return bookmark;
}

StoryEngine::StoryEngine(std::shared_ptr<const BranchingFilm> film)
    : m_film(std::move(film))
{
    start();
}

void StoryEngine::start(const std::optional<Bookmark> &bookmark)
{
    m_history.clear();
    m_finished = false;
    m_state = m_film->initialState();
    m_entryElapsedMs = 0;
    const Segment *first = m_film->segment(m_film->initialSegment());
    if (bookmark) {
        // A story that reached its credits starts again from the beginning,
        // keeping what it remembers.
        for (auto it = bookmark->state.begin(); it != bookmark->state.end(); ++it) {
            m_state.insert(it.key(), it.value());
        }
        if (!bookmark->finished) {
            if (const Segment *saved = m_film->segment(bookmark->segmentId)) {
                first = saved;
                m_entryElapsedMs = bookmark->elapsedMs;
            }
        }
    }
    enter(first);
}

void StoryEngine::enter(const Segment *segment)
{
    m_segment = segment;
    m_entryState = m_state;
    m_live = QVector<bool>(segment->moments.size(), false);
    m_pending = {};
    m_lastMs = segment->startMs;
    m_history.push_back(segment->id);
    if (segment->credits) {
        m_finished = true;
    }
}

void StoryEngine::apply(const QJsonObject &impression)
{
    for (auto it = impression.begin(); it != impression.end(); ++it) {
        m_state.insert(it.key(), it.value());
    }
}

QString StoryEngine::resolveNext(QJsonObject *state) const
{
    QString next;
    if (m_pending.moment >= 0) {
        const Choice &choice = m_segment->moments.at(m_pending.moment).choices.at(m_pending.choice);
        if (!choice.segmentId.isEmpty()) {
            next = choice.segmentId;
        } else if (!choice.groupId.isEmpty()) {
            next = m_film->resolveGroup(choice.groupId, *state);
        }
        // The choice's own state applies after it has been resolved, as in
        // the reference player, and before the segment's group is.
        for (auto it = choice.impression.begin(); it != choice.impression.end(); ++it) {
            state->insert(it.key(), it.value());
        }
    }
    if (next.isEmpty() && m_film->hasGroup(m_segment->id)) {
        next = m_film->resolveGroup(m_segment->id, *state);
    }
    if (next.isEmpty()) {
        next = m_segment->defaultNext;
    }
    return next;
}

QString StoryEngine::plannedNext() const
{
    QJsonObject state = m_state;
    return resolveNext(&state);
}

std::optional<qint64> StoryEngine::stopMs() const
{
    if (!m_segment->endMs) {
        return std::nullopt;
    }
    const Segment *next = m_film->segment(plannedNext());
    if (next != nullptr && next->startMs == *m_segment->endMs) {
        return std::nullopt;
    }
    return *m_segment->endMs;
}

StoryEngine::Step StoryEngine::leave(qint64 atMs, bool halted)
{
    QJsonObject state = m_state;
    const QString nextId = resolveNext(&state);
    m_state = state;
    const Segment *next = m_film->segment(nextId);
    Step step;
    if (next == nullptr) {
        // Nowhere left to go: the story is over.
        step.exit = true;
        return step;
    }
    m_entryElapsedMs += std::max<qint64>(0, atMs - m_segment->startMs);
    const bool continuesInFile = !halted && m_segment->endMs && atMs >= *m_segment->endMs
        && next->startMs == *m_segment->endMs;
    enter(next);
    if (!continuesInFile) {
        step.seekToMs = next->startMs;
    }
    return step;
}

StoryEngine::Step StoryEngine::advance(qint64 ms)
{
    Step step;
    if (ms < m_segment->startMs) {
        return step;
    }
    // A segment the story goes on to that follows in the file plays without a
    // seek, so one position can cross into it (and, for a short one, through
    // it).
    while (m_segment->endMs && ms >= *m_segment->endMs) {
        const qint64 end = *m_segment->endMs;
        // The moments still live at the end close first, as playback passes
        // the end of their stretch; the selection is read before that.
        Step left = leave(end);
        if (left.exit || left.seekToMs) {
            return left;
        }
    }
    m_lastMs = ms;
    updateMoments(ms, &step);
    return step;
}

StoryEngine::Step StoryEngine::finishSegment()
{
    if (!m_segment->endMs) {
        return {};
    }
    // Playback halted on the last frame before the end, so even a segment
    // that follows in the file is reached by a seek: a halted file does not
    // play on by itself.
    return leave(*m_segment->endMs, true);
}

void StoryEngine::updateMoments(qint64 ms, Step *step)
{
    for (qsizetype index = 0; index < m_segment->moments.size(); ++index) {
        const Moment &moment = m_segment->moments.at(index);
        const bool live = ms >= moment.startMs && ms < moment.endMs
            && m_film->holds(moment.precondition, m_state);
        if (live == m_live.at(index)) {
            continue;
        }
        m_live[index] = live;
        if (!live) {
            // A choice point that closes before its segment does takes its
            // selection with it.
            if (m_pending.moment == index) {
                m_pending = {};
            }
            continue;
        }
        apply(moment.impression);
        if (moment.isChoicePoint()) {
            m_pending = {static_cast<int>(index), moment.defaultIndex, false};
        } else if (moment.kind == Moment::Kind::Exit) {
            step->exit = true;
        }
    }
}

const Moment *StoryEngine::choicePoint() const
{
    return m_pending.moment >= 0 ? &m_segment->moments.at(m_pending.moment) : nullptr;
}

bool StoryEngine::choiceShown() const
{
    const Moment *moment = choicePoint();
    return moment != nullptr && !m_pending.taken && m_lastMs >= moment->displayMs
        && m_lastMs < moment->hideMs;
}

int StoryEngine::selectedChoice() const
{
    return m_pending.choice;
}

bool StoryEngine::choiceTaken() const
{
    return m_pending.taken;
}

bool StoryEngine::choose(int index, Step *step)
{
    const Moment *moment = choicePoint();
    if (moment == nullptr || !choiceShown() || index < 0 || index >= moment->choices.size()) {
        return false;
    }
    m_pending.choice = index;
    m_pending.taken = true;
    if (moment->immediate) {
        const Step left = leave(m_lastMs);
        if (step != nullptr) {
            *step = left;
        }
    }
    return true;
}

bool StoryEngine::enterCode(const QString &digits, Step *step)
{
    const Moment *moment = choicePoint();
    if (moment == nullptr || moment->kind != Moment::Kind::Code) {
        return false;
    }
    return choose(digits == moment->code ? 0 : 1, step);
}

qint64 StoryEngine::elapsedMs(qint64 ms) const
{
    qint64 into = std::max<qint64>(0, ms - m_segment->startMs);
    if (m_segment->endMs) {
        into = std::min(into, *m_segment->endMs - m_segment->startMs);
    }
    return m_entryElapsedMs + into;
}

Bookmark StoryEngine::bookmark() const
{
    if (m_finished) {
        return {m_film->initialSegment(), m_state, 0, true};
    }
    return {m_segment->id, m_entryState, m_entryElapsedMs, false};
}

} // namespace story
