#pragma once

#include "source_index.h"

#include <QList>
#include <QString>

namespace monitor::source {

// The result of resolving a DWARF path against a local source checkout.
// A match is deliberately explicit about checksum verification so callers can
// keep showing a source preview while warning about stale files.
enum class MatchStatus {
    matched,
    matchedWithoutChecksum,
    checksumMismatch,
    ambiguous,
    notFound,
    invalidPath
};

struct SourceVersion {
    QString root;
    QString commit;
    QString branch;
    QString describe;
    bool dirty = false;
    QString error;
    bool valid() const { return !commit.isEmpty(); }
};

struct MatchCandidate {
    QString path;
    QString relativePath;
    QByteArray digest;
    int score = 0;
    bool checksumMatch = false;
    bool checksumKnown = false;
};

struct MatchResult {
    QString sourcePath;
    QString relativePath;
    QString localPath;
    QByteArray expectedDigest;
    QByteArray actualDigest;
    MatchStatus status = MatchStatus::notFound;
    int confidence = 0;
    QString reason;
    QList<MatchCandidate> candidates;
    SourceVersion version;
    bool matched() const
    {
        return status == MatchStatus::matched || status == MatchStatus::matchedWithoutChecksum;
    }
};

QString matchStatusText(MatchStatus status);

// Resolve one DWARF source path. The preferred path is buildRoot-relative.
// If that file is absent, the matcher searches localRoot for the same suffix
// and then for a unique basename. Search is bounded to keep a large checkout
// responsive.
MatchResult matchFile(const QString &sourcePath, const QByteArray &expectedDigest,
                     const QString &buildRoot, const QString &localRoot,
                     int maxCandidates = 4096);

// Resolve every file in a parsed DWARF index. The result order is stable and
// follows Index::files so it can be used directly by a source table.
QList<MatchResult> matchIndex(const Index &index, const QString &buildRoot,
                              const QString &localRoot, int maxCandidates = 4096);

// Read the source checkout's immutable identity without invoking a shell.
// A missing Git checkout is reported in SourceVersion::error and is not fatal
// to source matching.
SourceVersion readSourceVersion(const QString &root, int timeoutMs = 2000);

} // namespace monitor::source
