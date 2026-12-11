#pragma once

#include "library.hpp"

#include <QAbstractListModel>
#include <QSortFilterProxyModel>

namespace audioroll::gui {

struct SoundEntry {
    int scene = 0;
    int id = 0;
    QString name, kind, set, sceneName;
};

// Playable entries of every folder scene, in folder then filename order.
class SoundModel : public QAbstractListModel {
    Q_OBJECT
public:
    enum Role { IdRole = Qt::UserRole + 1, NameRole, KindRole, SetRole, SceneRole, SceneNameRole };

    using QAbstractListModel::QAbstractListModel;
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    void reset(const MediaLibrary* library);
    int count(const QString& kind, int scene = -1) const;

private:
    std::vector<SoundEntry> entries_;
};

// Case-insensitive search of names, formats and folders, plus optional kind ("audio", "midi", or empty for all)
// and scene (-1 for all) filters.
class SoundFilterModel : public QSortFilterProxyModel {
    Q_OBJECT
    Q_PROPERTY(QString text READ text WRITE setText NOTIFY changed)
    Q_PROPERTY(QString kind READ kind WRITE setKind NOTIFY changed)
    Q_PROPERTY(int scene READ scene WRITE setScene NOTIFY changed)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    explicit SoundFilterModel(QObject* parent = nullptr);
    QString text() const { return text_; }
    QString kind() const { return kind_; }
    int scene() const { return scene_; }
    void setText(const QString& text);
    void setKind(const QString& kind);
    void setScene(int scene);
    int count() const { return rowCount(); }
    Q_INVOKABLE int rowOfSound(int scene, int id) const;

signals:
    void changed();
    void countChanged();

protected:
    bool filterAcceptsRow(int row, const QModelIndex& parent) const override;

private:
    QString text_, kind_;
    int scene_ = -1;
};

}
