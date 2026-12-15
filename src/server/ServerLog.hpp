#pragma once

#include <QLoggingCategory>

/// The media server's own category (`marquee.server`). Request lines are
/// logged without their query string, so a stream ticket never reaches a log.
Q_DECLARE_LOGGING_CATEGORY(logServer)
