#pragma once

#include "backend/nvcomputer.h"
#include <QVariantList>
#include <QVariantMap>

inline QVariantList calibrationHostEntries(const QVector<NvComputer*>& computers)
{
    QVariantList entries;
    for (const auto* computer : computers) {
        QReadLocker lock(&computer->lock);
        if (computer->canCalibratePyroWave()) {
            entries.append(QVariantMap{{"name", computer->name}, {"uuid", computer->uuid}});
        }
    }
    return entries;
}
