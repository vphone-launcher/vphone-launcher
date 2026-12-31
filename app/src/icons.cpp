// The apps' icons. Xcode writes them in Apple's own kind of PNG (CgBI: no zlib header, blue first, colours times alpha), which is put right here.
#include <QFile>
#include <QImage>
#include <QQuickImageProvider>
#include <QUrl>
#include <QtEndian>
#ifdef _WIN32
#include <QtZlib/zlib.h>
#else
#include <zlib.h>
#endif
static QByteArray chunk(const char *type, const QByteArray &d) { QByteArray o(4, 0), c = QByteArray(type, 4) + d; qToBigEndian<quint32>(d.size(), o.data()); QByteArray k(4, 0); qToBigEndian<quint32>(crc32(0, (const Bytef *)c.data(), c.size()), k.data()); return o + c + k; }
static QImage read(const QString &path) {
    QFile f(path); if (!f.open(QIODevice::ReadOnly) || f.size() > 20 << 20) return {}; const QByteArray b = f.readAll(); if (b.size() < 20 || b.mid(12, 4) != "CgBI") return QImage::fromData(b);
    QByteArray head, packed, out; for (qsizetype i = 8; i + 12 <= b.size();) { const quint32 n = qFromBigEndian<quint32>(b.data() + i); if (n > b.size() - i - 12) return {}; const QByteArray t = b.mid(i + 4, 4); if (t == "IHDR") head = b.mid(i + 8, n); else if (t == "IDAT") packed += b.mid(i + 8, n); i += 12 + n; }
    if (head.size() != 13) return {}; z_stream z{}; if (inflateInit2(&z, -15) != Z_OK) return {}; z.next_in = (Bytef *)packed.data(); z.avail_in = packed.size(); char buf[65536]; int r; do { z.next_out = (Bytef *)buf; z.avail_out = sizeof buf; r = inflate(&z, Z_NO_FLUSH); out.append(buf, sizeof buf - z.avail_out); } while (r == Z_OK && out.size() < 100 << 20); inflateEnd(&z);
    uLongf n = compressBound(out.size()); QByteArray again(n, 0); compress2((Bytef *)again.data(), &n, (const Bytef *)out.data(), out.size(), 1); again.resize(n);
    QImage m = QImage::fromData(b.left(8) + chunk("IHDR", head) + chunk("IDAT", again) + chunk("IEND", {})); if (m.isNull()) return m; m = m.convertToFormat(QImage::Format_RGBA8888).rgbSwapped(); return QImage(m.constBits(), m.width(), m.height(), m.bytesPerLine(), QImage::Format_RGBA8888_Premultiplied).copy(); }
struct Icons : QQuickImageProvider {
    Icons() : QQuickImageProvider(Image) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &want) override { QImage i = read(QUrl::fromPercentEncoding(id.toUtf8())); if (size) *size = i.size(); return want.isValid() && !i.isNull() ? i.scaled(want, Qt::KeepAspectRatio, Qt::SmoothTransformation) : i; }
};
QQuickImageProvider *icons() { return new Icons; }
