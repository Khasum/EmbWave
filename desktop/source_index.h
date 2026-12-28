#pragma once

#include <QMap>
#include <QStringList>
#include <optional>

namespace monitor::source {

struct Line {
    QString path;
    int number = 0;
    bool operator==(const Line &) const = default;
};

struct Instruction {
    QString text;
    QString function;
    std::optional<quint64> fileOffset;
    QList<Line> lines;
};

struct Tables {
    QByteArray decoded, disassembly, units, raw, segments;
};

struct Index {
    QString firstFile;
    QMap<QString,QMap<int,QList<quint64>>> files;
    QMap<quint64,Instruction> code;
    QMap<QString,QByteArray> md5;
    QString note;
};

// GNU binutils LC_ALL=C output. Locations are link addresses, never live pointers.
Index parse(const Tables &input);
QString normalized(QString path);
QString relative(const QString &sourcePath, const QString &buildRoot);
QString localPath(const QString &root, const QString &relativePath);

} // namespace monitor::source
