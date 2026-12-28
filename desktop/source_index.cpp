#include "source_index.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>
#include <limits>

namespace monitor::source {
namespace {

constexpr int maxFiles = 4096, maxRows = 200000, maxInstructions = 200000;

QString leaf(const QString &path) { return path.section('/',-1); }

QString resolve(const QString &base, const QString &path)
{
    if (path.isEmpty()) return {};
    if (path.startsWith('/') || base.isEmpty()) return normalized(path);
    return normalized(base + "/" + path);
}

// Do not split a complete dump into millions of individually allocated strings.
template <typename F>
void forLines(const QByteArray &bytes,F visit)
{
    qsizetype pos=0;
    while (pos<bytes.size()) {
        const auto next=bytes.indexOf('\n',pos);
        const auto end=next<0 ? bytes.size() : next;
        if (end-pos<=16384 && !visit(QString::fromUtf8(bytes.constData()+pos,end-pos).trimmed())) break;
        pos=end+1;
    }
}

// Several versions of readelf print slightly different prefixes before strings.
QString attribute(QString text)
{
    static const QRegularExpression prefix(
        R"(^(?:\((?:line_strp|strp|string)\)\s*)?(?:\([^)]*(?:offset|index):[^)]*\):\s*)?)");
    text=text.trimmed();
    return text.mid(prefix.match(text).capturedLength());
}

struct Unit { QString name, dir; };

QList<Unit> units(const QByteArray &input)
{
    QList<Unit> list;
    forLines(input,[&](const QString &s) {
        if (s.contains("(DW_TAG_compile_unit)")) list.append(Unit{});
        if (!list.isEmpty()) {
            if (s.contains("DW_AT_comp_dir")) list.last().dir=attribute(s.mid(s.indexOf(':')+1));
            if (s.contains("DW_AT_name ")) list.last().name=attribute(s.mid(s.indexOf(':')+1));
        }
        return list.size()<maxFiles;
    });
    return list;
}

struct Segment { quint64 start, size, offset; };
QList<Segment> segments(const QByteArray &bytes)
{
    QList<Segment> result;
    forLines(bytes,[&](const QString &s) {
        if (s.startsWith("LOAD ")) {
            const auto parts=s.simplified().split(' ');
            if (parts.size()>=8 && (parts.contains("E") || parts.contains("RE"))) {
                bool v=false,z=false,o=false;
                Segment seg{parts[2].toULongLong(&v,16),parts[4].toULongLong(&z,16),parts[1].toULongLong(&o,16)};
                if (v && z && o && seg.size<=std::numeric_limits<quint64>::max()-seg.offset)
                    result.append(seg);
            }
        }
        return result.size()<1024;
    });
    return result;
}

void readAssembly(Index &out,const Tables &input)
{
    const auto loads=segments(input.segments);
    const QRegularExpression function(R"(^[0-9a-fA-F]+\s+<(.+)>:$)");
    const QRegularExpression op(R"(^([0-9a-fA-F]{1,16}):\s+(.+)$)");
    QString name;
    forLines(input.disassembly,[&](const QString &s) {
        if (s.endsWith(">:")) {
            name=function.match(s).captured(1).left(240);
        } else if (!s.isEmpty() && s[0].isLetterOrNumber()) {
            const auto m=op.match(s);
            if (!m.hasMatch()) return true;
            const auto address=m.captured(1).toULongLong(nullptr,16);
            std::optional<quint64> offset;
            for (const auto &seg:loads) {
                if (address>=seg.start && address-seg.start<seg.size) {
                    offset=seg.offset+(address-seg.start);
                    break;
                }
            }
            out.code.insert(address,Instruction{m.captured(2).left(400),name,offset,{}});
            if (out.code.size()>=maxInstructions) {
                out.note="汇编超出 20 万条，仅预览已加载部分";
                return false;
            }
        }
        return true;
    });
}

// DWARF v5 may omit checksums entirely. GNU readelf renders a little-endian
// DW_FORM_data16 value as a number, not as the bytes used by md5sum.
void readChecksums(Index &out,const QByteArray &bytes)
{
    enum { None, Directories, Files } section=None;
    QMap<int,QString> dirs;
    const QRegularExpression directory(R"(^(\d+)\s+(.+)$)");
    const QRegularExpression file(
        R"(^\d+\s+(?:\(\w+\)\s+)?(\d+)\s+(?:\(data16\)\s+)?0x([0-9a-fA-F]{1,32})\s+(.+)$)");
    forLines(bytes,[&](const QString &s) {
        if (s.startsWith("The Directory Table")) { dirs.clear(); section=Directories; }
        else if (s.startsWith("The File Name Table")) section=Files;
        else if (s.isEmpty() || s.startsWith("Line Number Statements:")) section=None;
        else if (section==Directories && dirs.size()<maxFiles) {
            const auto m=directory.match(s);
            if (m.hasMatch()) dirs.insert(m.captured(1).toInt(),normalized(attribute(m.captured(2))));
        } else if (section==Files) {
            const auto m=file.match(s);
            if (!m.hasMatch()) return true;
            const auto name=resolve(dirs.value(m.captured(1).toInt()),attribute(m.captured(3)));
            if (!out.files.contains(name)) return true;
            auto hash=QByteArray::fromHex(m.captured(2).toLatin1().rightJustified(32,'0'));
            std::reverse(hash.begin(),hash.end());
            if (out.md5.contains(name) && out.md5.value(name)!=hash) hash.clear();
            out.md5.insert(name,hash);
        }
        return true;
    });
}

} // namespace

QString normalized(QString path)
{
    if (path.isEmpty() || path.size()>4096 || path.startsWith("//") ||
        path.contains('\\') || path.contains(':') || path.contains(QChar::ReplacementCharacter)) return {};
    for (const QChar c:path)
        if (c.category()==QChar::Other_Control || c.category()==QChar::Other_Format) return {};
    return QDir::cleanPath(path);
}

QString relative(const QString &sourcePath,const QString &buildRoot)
{
    const QString path=normalized(sourcePath), root=normalized(buildRoot);
    if (root.isEmpty() || path.isEmpty()) return {};
    if (root=="." && !path.startsWith('/') && !path.startsWith("../") && path!="..") return path;
    const QString prefix=root=="/" ? root : root+"/";
    return path.startsWith(prefix) ? path.mid(prefix.size()) : QString();
}

QString localPath(const QString &root,const QString &relativePath)
{
    const auto rel=normalized(relativePath);
    if (root.isEmpty() || rel.isEmpty() || rel.startsWith('/') || rel==".." || rel.startsWith("../"))
        return {};
    const QFileInfo base(root);
    auto canonical=base.canonicalFilePath();
    if (!base.isDir() || canonical.isEmpty()) return {};
    if (!canonical.endsWith('/')) canonical+='/';
    const QFileInfo file(canonical+rel);
    if (!file.isFile()) return {};
    const auto actual=file.canonicalFilePath();
    return actual.startsWith(canonical) ? actual : QString();
}

Index parse(const Tables &input)
{
    Index out;
    readAssembly(out,input);
    const auto compilation=units(input.units);
    const QRegularExpression row(
        R"(^(.+?)\s+(\d+|-)\s+(0x[0-9a-fA-F]+|0)(?:\s+\d+)?(?:\s+x)?$)");
    QString dir,cu,active;
    int unit=-1, count=0;
    // A decoded line row covers the interval up to the next address in
    // its sequence. Retain all same-address rows as ambiguous preview
    // candidates. Never extend an interval past an end_sequence row.
    quint64 previous=0;
    qsizetype work=0;
    QList<Line> pending;
    auto finish=[&](quint64 end) {
        if (previous>=end || pending.isEmpty()) return;
        auto it=out.code.lowerBound(previous);
        while (it!=out.code.end() && it.key()<end) {
            if (++work>maxInstructions*2) break;
            if (it->lines.isEmpty()) it->lines=pending;
            ++it;
        }
    };
    forLines(input.decoded,[&](const QString &s) {
        if (s.isEmpty() || s.startsWith("File name")) return true;
        if (s.startsWith("CU: ") && s.endsWith(':')) {
            pending.clear();
            ++unit;
            const auto name=s.mid(4,s.size()-5).trimmed();
            dir.clear();
            if (unit<compilation.size() && leaf(compilation[unit].name)==leaf(name))
                dir=normalized(compilation[unit].dir);
            cu=active=resolve(dir,name);
            return true;
        }
        if (s.endsWith(':') || s.endsWith(":[++]")) {
            active=resolve(dir,s.left(s.lastIndexOf(':')));
            return true;
        }
        const auto m=row.match(s);
        if (!m.hasMatch()) return true;
        if (++count>maxRows || out.files.size()>=maxFiles || work>maxInstructions*2) {
            out.note="行表已达到受限预览上限";
            return false;
        }
        bool ok=false;
        const auto address=m.captured(3).toULongLong(&ok,16);
        if (!ok) { pending.clear(); return true; }
        if (previous!=address || m.captured(2)=="-") {
            finish(address);
            pending.clear();
        }
        previous=address;
        if (m.captured(2)=="-") { active=cu; return true; }
        const auto name=m.captured(1);
        const int number=m.captured(2).toInt();
        if (number<=0 || name.startsWith('<')) return true;
        const auto path=(name==leaf(active)) ? active : name==leaf(cu) ? cu : resolve(dir,name);
        if (path.isEmpty()) return true;
        if (out.firstFile.isEmpty() || (path==cu && out.firstFile.startsWith("/usr/"))) out.firstFile=path;
        auto &addresses=out.files[path][number];
        if (addresses.isEmpty() || addresses.constLast()!=address) addresses.append(address);
        Line line{path,number};
        if (pending.size()<256 && !pending.contains(line)) pending.append(line);
        return true;
    });
    for (auto file=out.files.begin(); file!=out.files.end(); ++file) {
        for (auto &addresses:file.value()) {
            std::sort(addresses.begin(),addresses.end());
            addresses.erase(std::unique(addresses.begin(),addresses.end()),addresses.end());
        }
    }
    readChecksums(out,input.raw);
    return out;
}

} // namespace monitor::source
