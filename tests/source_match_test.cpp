#include "source_match.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QDebug>

using namespace monitor;

#define CHECK(expr) do { if (!(expr)) { qCritical()<<#expr<<"failed at"<<__LINE__; return 1; } } while(false)

namespace {

bool writeFile(const QString &path, const QByteArray &data)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    return file.write(data) == data.size();
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir temp;
    CHECK(temp.isValid());
    CHECK(QDir(temp.path()).mkpath("src"));
    const QByteArray contents = "int process(int x) { return x + 1; }\n";
    const QString local = temp.filePath("src/demo.cpp");
    CHECK(writeFile(local, contents));
    const auto digest = QCryptographicHash::hash(contents, QCryptographicHash::Md5);

    auto hit = source::matchFile("/build/src/demo.cpp", digest, "/build", temp.path());
    CHECK(hit.matched());
    CHECK(hit.status == source::MatchStatus::matched);
    CHECK(hit.localPath == QFileInfo(local).canonicalFilePath());
    CHECK(hit.relativePath == "src/demo.cpp");
    CHECK(hit.actualDigest == digest);
    CHECK(hit.confidence == 100);
    CHECK(source::matchStatusText(hit.status).contains("MD5"));

    auto noDigest = source::matchFile("/build/src/demo.cpp", {}, "/build", temp.path());
    CHECK(noDigest.status == source::MatchStatus::matchedWithoutChecksum);
    CHECK(noDigest.matched());

    auto inferredRoot = source::matchFile("/build/src/demo.cpp", digest, {}, temp.path());
    CHECK(inferredRoot.status == source::MatchStatus::matched);
    CHECK(inferredRoot.localPath == QFileInfo(local).canonicalFilePath());

    auto stale = source::matchFile("/build/src/demo.cpp", QByteArray(16, '\x01'), "/build", temp.path());
    CHECK(stale.status == source::MatchStatus::checksumMismatch);
    CHECK(!stale.matched());

    // A path from another checkout can still be resolved by its relative suffix.
    CHECK(QDir(temp.path()).mkpath("nested/src"));
    const QString nested = temp.filePath("nested/src/demo.cpp");
    CHECK(writeFile(nested, contents));
    QFile::remove(local);
    auto suffix = source::matchFile("/build/src/demo.cpp", digest, "/build", temp.path());
    CHECK(suffix.status == source::MatchStatus::matched);
    CHECK(suffix.localPath == QFileInfo(nested).canonicalFilePath());
    CHECK(suffix.confidence == 100);

    // Equal suffixes are intentionally surfaced as ambiguous.
    CHECK(QDir(temp.path()).mkpath("a/src"));
    CHECK(QDir(temp.path()).mkpath("b/src"));
    CHECK(writeFile(temp.filePath("a/src/other.cpp"), contents));
    CHECK(writeFile(temp.filePath("b/src/other.cpp"), contents));
    auto ambiguous = source::matchFile("/build/src/other.cpp", {}, "/build", temp.path());
    CHECK(ambiguous.status == source::MatchStatus::ambiguous);
    CHECK(!ambiguous.matched());
    CHECK(ambiguous.candidates.size() == 2);

    source::Index index;
    index.files.insert("/build/src/demo.cpp", {{1, {0x1000}}});
    index.files.insert("/build/src/missing.cpp", {{2, {0x1004}}});
    index.md5.insert("/build/src/demo.cpp", digest);
    const auto rows = source::matchIndex(index, "/build", temp.path());
    CHECK(rows.size() == 2);
    CHECK(rows.first().sourcePath == "/build/src/demo.cpp");
    CHECK(rows.last().status == source::MatchStatus::notFound);

    auto badRoot = source::readSourceVersion(temp.path());
    CHECK(!badRoot.valid());
    CHECK(!badRoot.error.isEmpty());

    const auto repo = qEnvironmentVariable("EMBWAVE_SOURCE_ROOT");
    if (!repo.isEmpty()) {
        const auto version = source::readSourceVersion(repo);
        CHECK(version.valid());
        CHECK(version.commit.size() >= 7);
    }
    qInfo() << "source_match_test passed";
    return 0;
}
