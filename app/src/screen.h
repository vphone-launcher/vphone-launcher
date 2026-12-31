// The live picture of a phone, which also takes the mouse as a finger and the keyboard.
#pragma once
#include "phone.h"
#include <QQuickItem>
#include <QSet>
extern std::atomic<int> g_shown;                                    // pictures brought to the graphics card, for tests
class ScreenItem : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(Phone *phone READ phone WRITE setPhone NOTIFY phoneChanged)
    Q_PROPERTY(int pause MEMBER pause)                                 // at least so many ms between two pictures
    Q_PROPERTY(bool touch READ touch WRITE setTouch NOTIFY touchChanged)
    Q_PROPERTY(bool picture MEMBER picture NOTIFY pictureChanged)      // there is something to show
    Q_PROPERTY(bool stir MEMBER stir NOTIFY stirChanged)               // give the graphics card work (Stir.qml)
public:
    explicit ScreenItem(QQuickItem *parent = nullptr); Phone *phone() const { return p; } void setPhone(Phone *q); bool touch() const { return takes; } void setTouch(bool t);
signals:
    void phoneChanged(); void touchChanged(); void pictureChanged(); void stirChanged();
protected:
    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
    void hoverMoveEvent(QHoverEvent *e) override; void mousePressEvent(QMouseEvent *e) override; void mouseMoveEvent(QMouseEvent *e) override; void mouseReleaseEvent(QMouseEvent *e) override; void mouseUngrabEvent() override; void wheelEvent(QWheelEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override; void keyReleaseEvent(QKeyEvent *e) override; void focusOutEvent(QFocusEvent *e) override; void itemChange(ItemChange c, const ItemChangeData &d) override;
private:
    void news(); void finger(int phase, QPointF at); void lift(); void moved(); bool key(QKeyEvent *e, bool down);
    QPointer<Phone> p; int pause = 0; bool takes = false, picture = false, stir = false, down = false, late = false; int edge = 0; quint64 drawn = 0; std::weak_ptr<Boot> drawnOf; QPointF last, roll; QSet<int> held; QElapsedTimer since, drew; QTimer wheel, calm; quint64 fast = 0;
};
