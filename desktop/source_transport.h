#pragma once

#include <QByteArray>
#include <QString>
#include <functional>

namespace monitor {
enum class SourceOp { DecodedLines, Disassembly, ReadFile, Digest, RawLines, Segments, Units };
struct SourceRequest {
    SourceOp op;
    QString path;
    QString root;
    QString buildId={}; // Optional expected ELF Build ID for module metadata only.
};
struct SourceReply {
    QByteArray data;
    QString error;
    bool stale=false;
};
using SourceFetch = std::function<SourceReply(const SourceRequest&)>;

struct SshConfig;
// Dedicated, short-lived SSH requests on a worker. All argv and limits are
// defined by the application. Untrusted DWARF paths never become shell syntax.
SourceReply readSource(const SshConfig &config, const SourceRequest &request);
SourceReply cacheSymbols(const SshConfig &config, const QString &buildId, const QByteArray &file);
QString debugBuildId(QByteArrayView file);
} // namespace monitor
