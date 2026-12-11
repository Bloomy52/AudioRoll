#pragma once

#include <QColor>

namespace audioroll::gui {

// Distinct, evenly lit hues so neighbouring tracks stay readable on the dark roll.
inline QColor trackColor(unsigned track) {
    return QColor::fromHslF(((track * 47u + 330u) % 360u) / 360.0, 0.78, 0.64);
}

}
