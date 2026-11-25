#include "story/BranchingFilm.hpp"

#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>

#include <algorithm>
#include <cmath>

#include "support/Logging.hpp"

namespace story
{
namespace
{
// A remux or a different container can report the master a little longer or
// shorter; a single-path cut is an hour and a half shorter.
constexpr qint64 kDurationToleranceMs = 3000;

[[nodiscard]] bool truthy(const QJsonValue &value)
{
    switch (value.type()) {
    case QJsonValue::Bool:
        return value.toBool();
    case QJsonValue::Double: {
        const double number = value.toDouble();
        return number != 0.0 && !std::isnan(number);
    }
    case QJsonValue::String:
        return !value.toString().isEmpty();
    case QJsonValue::Array:
    case QJsonValue::Object:
        return true;
    case QJsonValue::Null:
    case QJsonValue::Undefined:
        return false;
    }
    return false;
}

/// JavaScript's `==`, for the values a precondition compares: two strings or
/// two booleans compare by value, a boolean against a string as numbers.
[[nodiscard]] bool looselyEqual(const QJsonValue &left, const QJsonValue &right)
{
    const auto isNullish = [](const QJsonValue &value) {
        return value.isNull() || value.isUndefined();
    };
    if (isNullish(left) || isNullish(right)) {
        return isNullish(left) && isNullish(right);
    }
    if (left.type() == right.type()) {
        return left == right;
    }
    const auto toNumber = [](const QJsonValue &value) {
        if (value.isBool()) {
            return value.toBool() ? 1.0 : 0.0;
        }
        if (value.isDouble()) {
            return value.toDouble();
        }
        const QString text = value.toString().trimmed();
        if (text.isEmpty()) {
            return 0.0;
        }
        bool ok = false;
        const double number = text.toDouble(&ok);
        return ok ? number : std::nan("");
    };
    return toNumber(left) == toNumber(right);
}

[[nodiscard]] QJsonValue evaluate(const QJsonValue &expression, const QJsonObject &state)
{
    if (!expression.isArray()) {
        // Literals stand for themselves. Anything else the reference player
        // does not understand it treats as true.
        if (expression.isBool() || expression.isString()) {
            return expression;
        }
        return QJsonValue(true);
    }
    const QJsonArray terms = expression.toArray();
    const QString op = terms.isEmpty() ? QString() : terms.at(0).toString();
    if (op == QLatin1String("persistentState")) {
        return state.value(terms.at(1).toString());
    }
    if (op == QLatin1String("not")) {
        return QJsonValue(!truthy(evaluate(terms.at(1), state)));
    }
    if (op == QLatin1String("and") || op == QLatin1String("or")) {
        // `&&` and `||` yield the operand that decided them.
        const bool isAnd = op == QLatin1String("and");
        QJsonValue last(isAnd);
        for (qsizetype index = 1; index < terms.size(); ++index) {
            last = evaluate(terms.at(index), state);
            if (truthy(last) != isAnd) {
                return last;
            }
        }
        return last;
    }
    if (op == QLatin1String("eql") && terms.size() == 3) {
        return QJsonValue(looselyEqual(evaluate(terms.at(1), state), evaluate(terms.at(2), state)));
    }
    qCWarning(logPlayback) << "story: unsupported precondition" << expression;
    return QJsonValue(true);
}

[[nodiscard]] QJsonObject objectOrEmpty(const QJsonValue &value)
{
    return value.isObject() ? value.toObject() : QJsonObject();
}

[[nodiscard]] std::optional<Moment> readMoment(const QJsonObject &object, QString *error)
{
    Moment moment;
    const QString kind = object.value(QLatin1String("kind")).toString();
    if (kind == QLatin1String("choice")) {
        moment.kind = Moment::Kind::Choice;
    } else if (kind == QLatin1String("code")) {
        moment.kind = Moment::Kind::Code;
    } else if (kind == QLatin1String("impression")) {
        moment.kind = Moment::Kind::Impression;
    } else if (kind == QLatin1String("exit")) {
        moment.kind = Moment::Kind::Exit;
    } else {
        *error = QStringLiteral("unknown moment kind \"%1\"").arg(kind);
        return std::nullopt;
    }
    moment.startMs = object.value(QLatin1String("start")).toInteger();
    moment.endMs = object.value(QLatin1String("end")).toInteger();
    moment.displayMs = object.value(QLatin1String("display")).toInteger(moment.startMs);
    moment.hideMs = object.value(QLatin1String("hide")).toInteger(moment.endMs);
    moment.defaultIndex = object.value(QLatin1String("default")).toInt();
    moment.immediate = object.value(QLatin1String("immediate")).toBool();
    moment.question = object.value(QLatin1String("question")).toString();
    moment.code = object.value(QLatin1String("code")).toString();
    moment.precondition = object.value(QLatin1String("precondition"));
    moment.impression = objectOrEmpty(object.value(QLatin1String("impression")));
    for (const QJsonValue &entry : object.value(QLatin1String("choices")).toArray()) {
        const QJsonObject choiceObject = entry.toObject();
        Choice choice;
        choice.id = choiceObject.value(QLatin1String("id")).toString();
        choice.label = choiceObject.value(QLatin1String("label")).toString();
        choice.segmentId = choiceObject.value(QLatin1String("segment")).toString();
        choice.groupId = choiceObject.value(QLatin1String("group")).toString();
        choice.impression = objectOrEmpty(choiceObject.value(QLatin1String("impression")));
        choice.credits = choiceObject.value(QLatin1String("credits")).toBool();
        moment.choices.push_back(choice);
    }
    if (moment.endMs <= moment.startMs) {
        *error = QStringLiteral("moment at %1 ms has no length").arg(moment.startMs);
        return std::nullopt;
    }
    if (moment.isChoicePoint()
        && (moment.choices.isEmpty() || moment.defaultIndex < 0
            || moment.defaultIndex >= moment.choices.size())) {
        *error = QStringLiteral("choice point at %1 ms has no default choice").arg(moment.startMs);
        return std::nullopt;
    }
    if (moment.kind == Moment::Kind::Code && (moment.code.isEmpty() || moment.choices.size() < 2)) {
        *error = QStringLiteral("keypad at %1 ms has no code").arg(moment.startMs);
        return std::nullopt;
    }
    return moment;
}
} // namespace

QString foldTitle(const QString &title)
{
    QString folded;
    folded.reserve(title.size());
    for (const QChar character : title) {
        if (character.isLetterOrNumber()) {
            folded.append(character.toLower());
        }
    }
    return folded;
}

std::shared_ptr<const BranchingFilm> BranchingFilm::fromJson(const QByteArray &json, QString *error)
{
    QString scratch;
    QString &message = error != nullptr ? *error : scratch;
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(json, &parseError);
    if (!document.isObject()) {
        message = parseError.errorString();
        return nullptr;
    }
    const QJsonObject root = document.object();

    std::shared_ptr<BranchingFilm> film(new BranchingFilm());
    film->m_title = root.value(QLatin1String("title")).toString();
    const QJsonObject match = root.value(QLatin1String("match")).toObject();
    for (const QJsonValue &title : match.value(QLatin1String("titles")).toArray()) {
        film->m_matchKeys.push_back(foldTitle(title.toString()));
    }
    film->m_year = match.value(QLatin1String("year")).toInt();
    film->m_fileDurationMs = match.value(QLatin1String("durationMs")).toInteger();
    film->m_nominalDurationMs = root.value(QLatin1String("nominalDurationMs")).toInteger();
    film->m_initialSegment = root.value(QLatin1String("initialSegment")).toString();
    film->m_initialState = root.value(QLatin1String("initialState")).toObject();

    const QJsonObject preconditions = root.value(QLatin1String("preconditions")).toObject();
    for (auto it = preconditions.begin(); it != preconditions.end(); ++it) {
        film->m_preconditions.insert(it.key(), it.value());
    }
    const QJsonObject groups = root.value(QLatin1String("segmentGroups")).toObject();
    for (auto it = groups.begin(); it != groups.end(); ++it) {
        film->m_groups.insert(it.key(), it.value().toArray());
    }

    const QJsonObject segments = root.value(QLatin1String("segments")).toObject();
    for (auto it = segments.begin(); it != segments.end(); ++it) {
        const QJsonObject object = it.value().toObject();
        Segment segment;
        segment.id = it.key();
        segment.startMs = object.value(QLatin1String("start")).toInteger(-1);
        if (object.contains(QLatin1String("end"))) {
            segment.endMs = object.value(QLatin1String("end")).toInteger();
        }
        segment.defaultNext = object.value(QLatin1String("defaultNext")).toString();
        segment.credits = object.value(QLatin1String("credits")).toBool();
        segment.storyEnd = object.value(QLatin1String("storyEnd")).toBool();
        for (const QJsonValue &entry : object.value(QLatin1String("moments")).toArray()) {
            QString momentError;
            std::optional<Moment> moment = readMoment(entry.toObject(), &momentError);
            if (!moment) {
                message = QStringLiteral("segment %1: %2").arg(segment.id, momentError);
                return nullptr;
            }
            segment.moments.push_back(std::move(*moment));
        }
        film->m_order.push_back(segment.id);
        film->m_segments.insert(segment.id, std::move(segment));
    }
    std::sort(film->m_order.begin(), film->m_order.end(),
              [&film](const QString &left, const QString &right) {
                  return film->m_segments.value(left).startMs
                      < film->m_segments.value(right).startMs;
              });

    message = film->validate();
    if (!message.isEmpty()) {
        return nullptr;
    }
    return film;
}

QString BranchingFilm::validate() const
{
    if (m_segments.isEmpty() || !m_segments.contains(m_initialSegment)) {
        return QStringLiteral("the map has no initial segment");
    }
    if (m_matchKeys.isEmpty() || m_year <= 0 || m_fileDurationMs <= 0 || m_nominalDurationMs <= 0) {
        return QStringLiteral("the map does not say which film it is for");
    }
    // The segments tile the file: each starts where the one before it ends,
    // and only the last runs on to the end of the file.
    for (qsizetype index = 0; index < m_order.size(); ++index) {
        const Segment &segment = m_segments[m_order.at(index)];
        const bool last = index + 1 == m_order.size();
        if (segment.startMs < 0 || (index == 0 && segment.startMs != 0)) {
            return QStringLiteral("segment %1 starts at %2 ms").arg(segment.id).arg(segment.startMs);
        }
        if (!last) {
            const Segment &next = m_segments[m_order.at(index + 1)];
            if (!segment.endMs || *segment.endMs != next.startMs) {
                return QStringLiteral("segment %1 does not end where %2 starts")
                    .arg(segment.id, next.id);
            }
        } else if (segment.endMs) {
            return QStringLiteral("the last segment %1 has an end").arg(segment.id);
        }
        if (!segment.defaultNext.isEmpty() && !m_segments.contains(segment.defaultNext)) {
            return QStringLiteral("segment %1 defaults to unknown %2")
                .arg(segment.id, segment.defaultNext);
        }
        for (const Moment &moment : segment.moments) {
            if (moment.startMs < segment.startMs
                || (segment.endMs && moment.endMs > *segment.endMs)) {
                return QStringLiteral("a moment of %1 lies outside it").arg(segment.id);
            }
            for (const Choice &choice : moment.choices) {
                if (!choice.segmentId.isEmpty() && !m_segments.contains(choice.segmentId)) {
                    return QStringLiteral("a choice in %1 leads to unknown %2")
                        .arg(segment.id, choice.segmentId);
                }
                if (!choice.groupId.isEmpty() && !m_groups.contains(choice.groupId)) {
                    return QStringLiteral("a choice in %1 names unknown group %2")
                        .arg(segment.id, choice.groupId);
                }
            }
        }
    }
    for (auto it = m_groups.cbegin(); it != m_groups.cend(); ++it) {
        for (const QJsonValue &entry : it.value()) {
            if (entry.isString()) {
                if (!m_segments.contains(entry.toString())) {
                    return QStringLiteral("group %1 names unknown segment %2")
                        .arg(it.key(), entry.toString());
                }
                continue;
            }
            const QJsonObject object = entry.toObject();
            const QString segment = object.value(QLatin1String("segment")).toString();
            const QString group = object.value(QLatin1String("segmentGroup")).toString();
            const QString precondition = object.value(QLatin1String("precondition")).toString();
            if (!segment.isEmpty() && !m_segments.contains(segment)) {
                return QStringLiteral("group %1 names unknown segment %2").arg(it.key(), segment);
            }
            if (!group.isEmpty() && !m_groups.contains(group)) {
                return QStringLiteral("group %1 names unknown group %2").arg(it.key(), group);
            }
            if (segment.isEmpty() && group.isEmpty()) {
                return QStringLiteral("group %1 has an empty entry").arg(it.key());
            }
            if (!precondition.isEmpty() && !m_preconditions.contains(precondition)) {
                return QStringLiteral("group %1 names unknown precondition %2")
                    .arg(it.key(), precondition);
            }
        }
    }
    return {};
}

std::shared_ptr<const BranchingFilm> BranchingFilm::bandersnatch()
{
    static const std::shared_ptr<const BranchingFilm> film = [] {
        QFile file(QStringLiteral(":/qt/qml/Marquee/resources/interactive/bandersnatch.json"));
        if (!file.open(QIODevice::ReadOnly)) {
            qCWarning(logPlayback) << "story: the Bandersnatch map is missing";
            return std::shared_ptr<const BranchingFilm>();
        }
        QString error;
        auto loaded = fromJson(file.readAll(), &error);
        if (!loaded) {
            qCWarning(logPlayback) << "story: the Bandersnatch map is broken:" << error;
        }
        return loaded;
    }();
    return film;
}

bool BranchingFilm::matchesTitle(const QString &title, int year) const
{
    return year == m_year && m_matchKeys.contains(foldTitle(title));
}

bool BranchingFilm::matchesDuration(double seconds) const
{
    if (!(seconds > 0.0)) {
        return false;
    }
    const auto milliseconds = static_cast<qint64>(std::llround(seconds * 1000.0));
    return std::abs(milliseconds - m_fileDurationMs) <= kDurationToleranceMs;
}

const Segment *BranchingFilm::segment(const QString &id) const
{
    const auto it = m_segments.constFind(id);
    return it == m_segments.cend() ? nullptr : &it.value();
}

const Segment *BranchingFilm::segmentAt(qint64 ms) const
{
    // The order is by start, so the segment holding `ms` is the last one that
    // starts at or before it.
    const auto it = std::upper_bound(m_order.cbegin(), m_order.cend(), ms,
                                     [this](qint64 value, const QString &id) {
                                         return value < m_segments[id].startMs;
                                     });
    if (it == m_order.cbegin()) {
        return nullptr;
    }
    return segment(*std::prev(it));
}

QStringList BranchingFilm::segmentIds() const
{
    return m_order;
}

bool BranchingFilm::holds(const QJsonValue &expression, const QJsonObject &state) const
{
    if (expression.isUndefined() || expression.isNull()) {
        return true;
    }
    return truthy(evaluate(expression, state));
}

bool BranchingFilm::namedPreconditionHolds(const QString &id, const QJsonObject &state) const
{
    const auto it = m_preconditions.constFind(id);
    return it == m_preconditions.cend() || holds(it.value(), state);
}

bool BranchingFilm::hasGroup(const QString &groupId) const
{
    return m_groups.contains(groupId);
}

QString BranchingFilm::resolveGroup(const QString &groupId, const QJsonObject &state) const
{
    // The reference player collects every entry that holds and takes the
    // first, so a nested group that resolves to nothing still occupies its
    // place in that list: when it comes first, the group resolves to nothing.
    const auto it = m_groups.constFind(groupId);
    if (it == m_groups.cend()) {
        return {};
    }
    for (const QJsonValue &entry : it.value()) {
        if (entry.isString()) {
            const QString segmentId = entry.toString();
            if (namedPreconditionHolds(segmentId, state)) {
                return segmentId;
            }
            continue;
        }
        const QJsonObject object = entry.toObject();
        const QString precondition = object.value(QLatin1String("precondition")).toString();
        if (!precondition.isEmpty() && !namedPreconditionHolds(precondition, state)) {
            continue;
        }
        const QString nested = object.value(QLatin1String("segmentGroup")).toString();
        if (!nested.isEmpty()) {
            return resolveGroup(nested, state);
        }
        return object.value(QLatin1String("segment")).toString();
    }
    return {};
}

} // namespace story
