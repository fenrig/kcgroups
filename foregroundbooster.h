// SPDX-FileCopyrightText: 2020 Henri Chain <henri.chain@enioka.com>
//
// SPDX-License-Identifier: LGPL-2.1-or-later

#ifndef FOREGROUNDBOOSTER_H
#define FOREGROUNDBOOSTER_H
#include <QHash>
#include <QLoggingCategory>
#include <QObject>
#include <tasksmodel.h>
#include <KApplicationScope>

class KApplicationScope;
class QDBusPendingCall;

class ForegroundBooster : public QObject
{
public:
    ForegroundBooster(QObject *parent = nullptr);
    ~ForegroundBooster();

public Q_SLOTS:
    void onActiveWindowChanged();
    void onWindowRemoved(const QModelIndex &parent, int first, int last);

private:
    void setSystem76ForegroundCgroup(const QString &cgroup);
    void clearSystem76ForegroundCgroup();
    QString system76SchedulerCgroupPath(const QString &cgroup) const;
    void logSystem76SchedulerCallFailure(const QString &method, const QDBusPendingCall &call) const;

    TaskManager::TasksModel *m_tasksModel;

    uint m_currentPid = 0;
    QString m_currentAppid;
    QHash<uint, KApplicationScope *> m_appsByPid;
    QString m_system76SchedulerLastCgroup;
    QString m_system76SchedulerLastServiceOwner;

    CGroupDeviceMemoryLimitList m_boostedGPUMemoryLimit;
    CGroupDeviceMemoryLimitList m_nonBoostedGPUMemoryLimit;
};

Q_DECLARE_LOGGING_CATEGORY(kcgroupsLog)

#endif // FOREGROUNDBOOSTER_H
