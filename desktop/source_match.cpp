#include "source_match.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <algorithm>

namespace monitor::source {
namespace {

constexpr int exactPathScore = 100;
constexpr int suffixScore = 75;
constexpr int basenameScore = 45;

QString normalizedRoot(const QString &root)
{
    if (root.isEmpty()) return {};
    const QFileInfo info(root);
    return info.isDir() ? info.canonicalFilePath() : QString();
}

QByteArray digestFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Md5);
    while (!file.atEnd()) {
        const auto block = file.read(1024 * 1024);
        if (block.isEmpty() && !file.atEnd()) return {};
        hash.addData(block);
    }
    return hash.result();
}

bool samePath(const QString &a, const QString &b)
{
    return !a.isEmpty() && !b.isEmpty() &&
           QDir::cleanPath(QDir::fromNativeSeparators(a)) ==
               QDir::cleanPath(QDir::fromNativeSeparators(b));
}

MatchCandidate candidate(const QString &path, const QString &relative,
                         const QByteArray &expected, int score)
{
    MatchCandidate item;
    item.path = path;
    item.relativePath = relative;
    item.score = score;
    item.digest = digestFile(path);
    item.checksumKnown = !expected.isEmpty() && !item.digest.isEmpty();
    item.checksumMatch = item.checksumKnown && item.digest == expected;
    if (item.checksumMatch) item.score += 1000;
    else if (!expected.isEmpty() && !item.digest.isEmpty()) item.score -= 500;
    return item;
}

QString processOutput(const QString &root, const QStringList &args, int timeout, int *exitCode,
                      QString *error)
{
    QProcess process;
    process.setProgram(QStringLiteral("git"));
    process.setArguments(args);
    process.setWorkingDirectory(root);
    process.setProcessChannelMode(QProcess::SeparateChannels);
    process.start();
    if (!process.waitForStarted(timeout) || !process.waitForFinished(timeout)) {
        process.kill();
        if (error) *error = process.errorString();
        return {};
    }
    if (exitCode) *exitCode = process.exitCode();
    const auto output = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
    if (process.exitCode() != 0 && error)
        *error = QString::fromUtf8(process.readAllStandardError()).trimmed();
    return output;
}

} // namespace

QString matchStatusText(MatchStatus status)
{
    switch (status) {
    case MatchStatus::matched: return QStringLiteral("已匹配 · MD5 已验证");
    case MatchStatus::matchedWithoutChecksum: return QStringLiteral("已匹配 · 构建未提供摘要");
    case MatchStatus::checksumMismatch: return QStringLiteral("路径匹配 · MD5 不一致");
    case MatchStatus::ambiguous: return QStringLiteral("存在多个候选源码");
    case MatchStatus::invalidPath: return QStringLiteral("DWARF 路径无效或越界");
    case MatchStatus::notFound: return QStringLiteral("未找到本地源码");
    }
    return QStringLiteral("未知状态");
}

MatchResult matchFile(const QString &sourcePath, const QByteArray &expectedDigest,
                      const QString &buildRoot, const QString &localRoot, int maxCandidates)
{
    MatchResult result;
    result.sourcePath = sourcePath;
    result.expectedDigest = expectedDigest;
    const QString root = normalizedRoot(localRoot);
    const QString cleanSource = normalized(sourcePath);
    if (cleanSource.isEmpty() || root.isEmpty()) {
        result.status = MatchStatus::invalidPath;
        result.reason = QStringLiteral("源码路径或本地根目录无效");
        return result;
    }

    QString relFromBuild = buildRoot.trimmed().isEmpty()
        ? QString() : monitor::source::relative(cleanSource, buildRoot);
    // A replay may omit the compile root. Prefer preserving the path relative
    // to the selected checkout when DWARF already points into that checkout,
    // then fall back to a bounded suffix search below.
    if (relFromBuild.isEmpty()) {
        const QString prefix = root == "/" ? root : root + "/";
        if (cleanSource.startsWith(prefix))
            relFromBuild = cleanSource.mid(prefix.size());
        else
            relFromBuild = cleanSource.section('/', -3);
    }
    if (relFromBuild.isEmpty()) {
        result.status = MatchStatus::invalidPath;
        result.reason = QStringLiteral("源码不在构建根目录内");
        return result;
    }
    result.relativePath = relFromBuild;
    const QString direct = localPath(root, relFromBuild);
    if (!direct.isEmpty()) result.candidates.append(candidate(direct, relFromBuild, expectedDigest, exactPathScore));

    const QString suffix = QDir::cleanPath(QDir::fromNativeSeparators(relFromBuild));
    const QString leaf = QFileInfo(suffix).fileName();
    QDirIterator it(root, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
    int scanned = 0;
    while (it.hasNext() && scanned++ < std::max(1, maxCandidates)) {
        const QString path = it.next();
        if (samePath(path, direct)) continue;
        const QString rel = QDir::fromNativeSeparators(QDir(root).relativeFilePath(path));
        if (rel == suffix || rel.endsWith(QStringLiteral("/") + suffix))
            result.candidates.append(candidate(path, rel, expectedDigest, suffixScore));
        else if (!leaf.isEmpty() && QFileInfo(path).fileName() == leaf)
            result.candidates.append(candidate(path, rel, expectedDigest, basenameScore));
    }

    if (result.candidates.isEmpty()) {
        result.status = MatchStatus::notFound;
        result.reason = QStringLiteral("本地目录中没有同名源码");
        return result;
    }
    std::sort(result.candidates.begin(), result.candidates.end(), [](const auto &a, const auto &b) {
        if (a.score != b.score) return a.score > b.score;
        return a.path < b.path;
    });
    const auto &best = result.candidates.first();
    const bool sameScore = result.candidates.size() > 1 &&
        result.candidates.at(1).score == best.score;
    result.localPath = best.path;
    result.confidence = std::clamp(best.score, 0, 100);
    result.actualDigest = best.digest;
    if (sameScore && !best.checksumMatch) {
        result.status = MatchStatus::ambiguous;
        result.reason = QStringLiteral("多个候选的路径得分相同，请选择源码根目录");
    } else if (!expectedDigest.isEmpty() && !best.checksumMatch) {
        result.status = MatchStatus::checksumMismatch;
        result.reason = QStringLiteral("候选路径存在，但内容摘要与目标构建不一致");
    } else if (expectedDigest.isEmpty()) {
        result.status = MatchStatus::matchedWithoutChecksum;
        result.reason = QStringLiteral("按 DWARF 路径自动匹配，目标未提供文件摘要");
    } else {
        result.status = MatchStatus::matched;
        result.reason = QStringLiteral("按 DWARF 路径匹配并通过 MD5 校验");
    }
    return result;
}

QList<MatchResult> matchIndex(const Index &index, const QString &buildRoot,
                              const QString &localRoot, int maxCandidates)
{
    QList<MatchResult> results;
    for (auto it = index.files.cbegin(); it != index.files.cend(); ++it)
        results.append(matchFile(it.key(), index.md5.value(it.key()), buildRoot, localRoot,
                                 maxCandidates));
    return results;
}

SourceVersion readSourceVersion(const QString &root, int timeoutMs)
{
    SourceVersion result;
    result.root = normalizedRoot(root);
    if (result.root.isEmpty()) {
        result.error = QStringLiteral("源码根目录不存在");
        return result;
    }
    int code = -1;
    QString error;
    result.commit = processOutput(result.root, {"rev-parse", "HEAD"}, timeoutMs, &code, &error);
    if (code != 0 || result.commit.isEmpty()) {
        result.error = error.isEmpty() ? QStringLiteral("不是 Git 工作区或无法读取 HEAD") : error;
        result.commit.clear();
        return result;
    }
    result.branch = processOutput(result.root, {"branch", "--show-current"}, timeoutMs, &code, &error);
    result.describe = processOutput(result.root, {"describe", "--always", "--dirty"}, timeoutMs, &code, &error);
    int statusCode = -1;
    const auto status = processOutput(result.root, {"status", "--porcelain"}, timeoutMs, &statusCode, &error);
    result.dirty = statusCode == 0 && !status.isEmpty();
    return result;
}

} // namespace monitor::source
