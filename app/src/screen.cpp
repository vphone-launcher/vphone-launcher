#include "screen.h"
#include <QQuickWindow>
#include <QSGGeometryNode>
#include <QSGTexture>
#include <QSGTextureMaterial>
#include <cmath>
#include <rhi/qrhi.h>

std::atomic<int> g_shown{0};
// The phone's picture on the graphics card, brought up to date from the shared region only when it has changed.
class LiveTexture : public QSGTexture {
public:
    std::unique_ptr<QRhiTexture> t; std::shared_ptr<Boot> from; QSize size;
    qint64 comparisonKey() const override { return qint64(t.get()); } QRhiTexture *rhiTexture() const override { return t.get(); } QSize textureSize() const override { return size; }
    bool hasAlphaChannel() const override { return false; } bool hasMipmaps() const override { return true; }
    void commitTextureOperations(QRhi *rhi, QRhiResourceUpdateBatch *u) override {
        const auto b = std::move(from); from.reset(); if (!b) return; const Screen *s = b->screen(); const char *px = s ? b->at<char>(s->px[s->slot]) : nullptr; if (!px || !s->w || !s->h) return;
        const QSize z(s->w, s->h); if (!t || t->pixelSize() != z) { t.reset(rhi->newTexture(QRhiTexture::BGRA8, z, 1, QRhiTexture::MipMapped | QRhiTexture::UsedWithGenerateMips)); t->create(); size = z; }
        QRhiTextureSubresourceUploadDescription d(QByteArray::fromRawData(px, qsizetype(s->stride) * s->h)); d.setDataStride(s->stride); u->uploadTexture(t.get(), QRhiTextureUploadEntry(0, 0, d)); u->generateMips(t.get()); g_shown++; }
};
struct PictureNode : QSGGeometryNode {
    LiveTexture tex; QSGGeometry g{QSGGeometry::defaultAttributes_TexturedPoint2D(), 4}; QSGOpaqueTextureMaterial m;
    PictureNode() { tex.setFiltering(QSGTexture::Linear); tex.setMipmapFiltering(QSGTexture::Linear); m.setTexture(&tex); m.setFiltering(QSGTexture::Linear); m.setMipmapFiltering(QSGTexture::Linear); setGeometry(&g); setMaterial(&m); }
};
ScreenItem::ScreenItem(QQuickItem *parent) : QQuickItem(parent) {
    setFlag(ItemHasContents); since.start(); drew.start(); wheel.setSingleShot(true); wheel.setInterval(90); connect(&wheel, &QTimer::timeout, this, &ScreenItem::lift); calm.setSingleShot(true); calm.setInterval(600); connect(&calm, &QTimer::timeout, this, [this] { stir = false; emit stirChanged(); }); }
void ScreenItem::setPhone(Phone *q) { if (p == q) return; if (down) lift(); if (p) p->disconnect(this); p = q; if (p) connect(p, &Phone::frame, this, &ScreenItem::news, Qt::QueuedConnection); drawn = 0; drawnOf.reset(); emit phoneChanged(); news(); update(); }
void ScreenItem::setTouch(bool t) { if (takes == t) return; takes = t; setAcceptedMouseButtons(t ? Qt::LeftButton | Qt::RightButton : Qt::NoButton); setAcceptHoverEvents(t); emit touchChanged(); }
void ScreenItem::itemChange(ItemChange c, const ItemChangeData &d) { if (c == ItemVisibleHasChanged && d.boolValue) { drawnOf.reset(); update(); } QQuickItem::itemChange(c, d); }
void ScreenItem::news() {
    const Screen *s = p && p->boot ? p->boot->screen() : nullptr; if (const bool have = s && s->seq; have != picture) { picture = have; emit pictureChanged(); update(); } if (!s || !isVisible()) return;
    if (pause && drew.elapsed() < pause) { if (!late) { late = true; QTimer::singleShot(pause - drew.elapsed(), this, [this] { late = false; news(); }); } return; }
    drew.restart(); fast = since.elapsed() < 34 ? fast + 1 : 0; since.restart(); update(); }
QSGNode *ScreenItem::updatePaintNode(QSGNode *old, UpdatePaintNodeData *) {
    auto *n = static_cast<PictureNode *>(old); const auto b = p ? p->boot : nullptr; const Screen *s = b ? b->screen() : nullptr; if (!s || !s->seq || width() <= 0) { delete n; drawnOf.reset(); return nullptr; }
    const bool fresh = !n; if (!n) n = new PictureNode; QSGGeometry::updateTexturedRectGeometry(&n->g, boundingRect(), QRectF(0, 0, 1, 1)); n->markDirty(QSGNode::DirtyGeometry);
    if (const quint64 q = __atomic_load_n(&s->seq, __ATOMIC_ACQUIRE); fresh || q != drawn || drawnOf.lock() != b) { drawn = q; drawnOf = b; n->tex.from = b; n->markDirty(QSGNode::DirtyMaterial); } return n; }

// ---- the mouse is a finger -------------------------------------------------------------------------------------------------
static float unit(double v) { return v < 0 ? 0 : v > 0.9999 ? 0.9999f : float(v); }
void ScreenItem::finger(int phase, QPointF at) { if (!p || !p->boot || width() <= 0) return; const double x = at.x() / width(), y = at.y() / height(); if (phase == 0) edge = y > 0.965 ? 2 : y < 0.02 ? 1 : x < 0.02 ? 8 : x > 0.98 ? 4 : 0; last = at; p->boot->put(1, phase, 0, edge, unit(x), unit(y)); }
void ScreenItem::lift() { wheel.stop(); if (down) { down = false; finger(2, last); } }
void ScreenItem::moved() {                                             // a touch may follow: wake what has gone to sleep
    if (!p || !p->boot) return; p->boot->near(); if (!stir && !calm.isActive() && fast < 8 && drew.elapsed() > 200) { static QElapsedTimer warm; if (!warm.isValid() || warm.elapsed() > 2000) { warm.start(); stir = true; emit stirChanged(); calm.start(); } } }
void ScreenItem::hoverMoveEvent(QHoverEvent *e) { moved(); e->ignore(); }
void ScreenItem::mousePressEvent(QMouseEvent *e) { forceActiveFocus(Qt::MouseFocusReason); if (e->button() == Qt::RightButton) { if (p) p->press(0x40); return; } lift(); edge = 0; down = true; finger(0, e->position()); }
void ScreenItem::mouseMoveEvent(QMouseEvent *e) { if (down) finger(1, e->position()); }
void ScreenItem::mouseReleaseEvent(QMouseEvent *e) { if (e->button() == Qt::LeftButton && down) { last = e->position(); lift(); } }
void ScreenItem::mouseUngrabEvent() { lift(); }
void ScreenItem::wheelEvent(QWheelEvent *e) {                          // the wheel or two fingers on a touchpad: a finger that drags
    if (!takes || !p || !p->boot) { e->ignore(); return; } QPointF by = e->pixelDelta().isNull() ? QPointF(e->angleDelta()) * 0.6 : QPointF(e->pixelDelta()); const int side = qRound(rotation()); if (side) by = side == 90 ? QPointF(by.y(), -by.x()) : side == 180 ? -by : QPointF(-by.y(), by.x()); if (down && !wheel.isActive()) return; if (by.isNull()) return;
    if (down) if (const QPointF to = roll + by; side ? to.y() < 0 || to.x() < width() * 0.03 || to.y() > height() || to.x() > width() * 0.95 : to.x() < 0 || to.y() < height() * 0.03 || to.x() > width() || to.y() > height() * 0.95) lift();
    if (!down) { roll = side ? QPointF(qBound(width() * 0.08, e->position().x(), width() * 0.9), e->position().y()) : QPointF(e->position().x(), qBound(height() * 0.08, e->position().y(), height() * 0.9)); down = true; finger(0, roll); edge = 0; } roll += by; finger(1, roll); wheel.start(); }

// ---- the keyboard: Linux's key numbers to those of USB, which iOS takes --------------------------------------------------------
#ifdef _WIN32
// Windows' key numbers are those of the first PC keyboard, and so are Linux's up to 88. The others came later: 0x100 marks them.
static int linux_key(int n) {
    static const uint16_t more[][2] = {{0x11c, 96}, {0x11d, 97}, {0x135, 98}, {0x137, 99}, {0x138, 100}, {0x147, 102}, {0x148, 103}, {0x149, 104}, {0x14b, 105}, {0x14d, 106}, {0x14f, 107}, {0x150, 108}, {0x151, 109}, {0x152, 110}, {0x153, 111}, {0x15b, 125}, {0x15c, 126}, {0x145, 69}, {0x45, 119}};
    for (auto &m : more) if (m[0] == n) return m[1]; return n < 0x100 ? n : 0; }
#else
static int linux_key(int n) { return n - 8; }
#endif
static int usage(int code) {
    static const uint8_t t[] = {0, 0, 0, 0, 30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 28, 1, 14, 15, 57, 12, 13, 26, 27, 43, 43, 39, 40, 41, 51, 52, 53, 58, 59, 60, 61, 62, 63, 64,
        65, 66, 67, 68, 87, 88, 99, 70, 119, 110, 102, 104, 111, 107, 109, 106, 105, 108, 103, 69, 98, 55, 74, 78, 96, 79, 80, 81, 75, 76, 77, 71, 72, 73, 82, 83, 86};
    static const uint8_t mod[] = {29, 42, 56, 125, 97, 54, 100, 126}; for (int i = 0; i < 8; i++) if (mod[i] == code) return 0xe0 + i; for (int i = 4; i < int(sizeof t); i++) if (t[i] == code) return i; return 0; }
bool ScreenItem::key(QKeyEvent *e, bool on) {
    if (!takes || !p || !p->boot) return false; if (e->isAutoRepeat()) return true; if (e->key() == Qt::Key_Escape || e->key() == Qt::Key_F1) { if (on) p->press(e->key() == Qt::Key_F1 ? 0x30 : 0x40); return true; }
    const int u = usage(linux_key(int(e->nativeScanCode()))); if (!u) return false; if (on) held.insert(u); else if (!held.remove(u)) return true; p->boot->put(2, 7u << 16 | u, on, 0, 0, 0); return true; }
void ScreenItem::keyPressEvent(QKeyEvent *e) { e->setAccepted(key(e, true)); }
void ScreenItem::keyReleaseEvent(QKeyEvent *e) { e->setAccepted(key(e, false)); }
void ScreenItem::focusOutEvent(QFocusEvent *) { if (p && p->boot) for (int u : held) p->boot->put(2, 7u << 16 | u, 0, 0, 0, 0); held.clear(); }
