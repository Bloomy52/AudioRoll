#include "soundmodel.hpp"

#include <algorithm>

namespace audioroll::gui {

int SoundModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(entries_.size());
}

QVariant SoundModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) return {};
    const auto& entry = entries_[static_cast<std::size_t>(index.row())];
    switch (role) {
    case IdRole: return entry.id;
    case Qt::DisplayRole:
    case NameRole: return entry.name;
    case KindRole: return entry.kind;
    case SetRole: return entry.set;
    case SceneRole: return entry.scene;
    case SceneNameRole: return entry.sceneName;
    default: return {};
    }
}

QHash<int, QByteArray> SoundModel::roleNames() const {
    return {{IdRole, "soundId"}, {NameRole, "name"}, {KindRole, "kind"}, {SetRole, "set"},
            {SceneRole, "scene"}, {SceneNameRole, "sceneName"}};
}

void SoundModel::reset(const MediaLibrary* library) {
    beginResetModel();
    entries_.clear();
    for (std::size_t scene = 0; library && scene < library->scenes.size(); ++scene) {
        const auto& mediaScene = library->scenes[scene];
        const auto sceneName = QString::fromStdString(mediaScene.name);
        for (const auto& entry : mediaScene.entries) {
            entries_.push_back({
                static_cast<int>(scene),
                entry.id,
                QString::fromStdString(entry.name),
                entry.kind == MediaKind::Midi ? QStringLiteral("midi") : QStringLiteral("audio"),
                QString::fromStdString(entry.group),
                sceneName,
            });
        }
    }
    endResetModel();
}

int SoundModel::count(const QString& kind, int scene) const {
    return static_cast<int>(std::count_if(entries_.begin(), entries_.end(), [&](const SoundEntry& entry) {
        return entry.kind == kind && (scene < 0 || entry.scene == scene);
    }));
}

SoundFilterModel::SoundFilterModel(QObject* parent) : QSortFilterProxyModel(parent) {
    connect(this, &QAbstractItemModel::rowsInserted, this, &SoundFilterModel::countChanged);
    connect(this, &QAbstractItemModel::rowsRemoved, this, &SoundFilterModel::countChanged);
    connect(this, &QAbstractItemModel::modelReset, this, &SoundFilterModel::countChanged);
    connect(this, &QAbstractItemModel::layoutChanged, this, &SoundFilterModel::countChanged);
}

void SoundFilterModel::setText(const QString& text) {
    if (text == text_) return;
    text_ = text;
    invalidateFilter();
    emit changed();
}

void SoundFilterModel::setKind(const QString& kind) {
    if (kind == kind_) return;
    kind_ = kind;
    invalidateFilter();
    emit changed();
}

void SoundFilterModel::setScene(int scene) {
    if (scene == scene_) return;
    scene_ = scene;
    invalidateFilter();
    emit changed();
}

int SoundFilterModel::rowOfSound(int scene, int id) const {
    for (int row = 0; row < rowCount(); ++row) {
        const auto at = index(row, 0);
        if (data(at, SoundModel::SceneRole).toInt() == scene && data(at, SoundModel::IdRole).toInt() == id) return row;
    }
    return -1;
}

bool SoundFilterModel::filterAcceptsRow(int row, const QModelIndex& parent) const {
    const auto index = sourceModel()->index(row, 0, parent);
    if (!kind_.isEmpty() && sourceModel()->data(index, SoundModel::KindRole).toString() != kind_) return false;
    if (scene_ >= 0 && sourceModel()->data(index, SoundModel::SceneRole).toInt() != scene_) return false;
    if (text_.isEmpty()) return true;
    for (const auto role : {SoundModel::NameRole, SoundModel::SetRole, SoundModel::SceneNameRole}) {
        if (sourceModel()->data(index, role).toString().contains(text_, Qt::CaseInsensitive)) return true;
    }
    return sourceModel()->data(index, SoundModel::IdRole).toString() == text_;
}

}
