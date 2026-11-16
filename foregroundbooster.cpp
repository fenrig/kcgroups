// SPDX-FileCopyrightText: 2020 Henri Chain <henri.chain@enioka.com>
//
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "foregroundbooster.h"
#include <QtCore>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusReply>
#include <abstracttasksmodel.h>
#include <algorithm>
#include <charconv>
#include <fstream>

using namespace TaskManager;

static const auto system76SchedulerService = QStringLiteral("com.system76.Scheduler");
static const auto system76SchedulerPath = QStringLiteral("/com/system76/Scheduler");
static const auto system76SchedulerInterface = QStringLiteral("com.system76.Scheduler");
static const auto sysfsCgroupPrefix = QStringLiteral("/sys/fs/cgroup");

ForegroundBooster::ForegroundBooster(QObject *parent)
    : QObject(parent)
    , m_tasksModel(new TasksModel(this))

{
   connect(m_tasksModel, &TasksModel::activeTaskChanged, this, &ForegroundBooster::onActiveWindowChanged);
   connect(m_tasksModel,
           &TasksModel::dataChanged,
           [this](const QModelIndex &topLeft, const QModelIndex &bottomRight, const QList<int> &roles) {
               Q_UNUSED(topLeft)
               Q_UNUSED(bottomRight)
               if (roles.contains(AbstractTasksModel::IsWindow) || roles.isEmpty()) {
                   onActiveWindowChanged();
               }
           });
   connect(m_tasksModel, &TasksModel::activityChanged, this, &ForegroundBooster::onActiveWindowChanged);
   connect(m_tasksModel, &TasksModel::virtualDesktopChanged, this, &ForegroundBooster::onActiveWindowChanged);
   connect(m_tasksModel, &TasksModel::countChanged, this, &ForegroundBooster::onActiveWindowChanged);
   connect(m_tasksModel, &TasksModel::rowsAboutToBeRemoved, this, &ForegroundBooster::onWindowRemoved);

    CGroupDeviceMemoryLimit limit;

    std::ifstream capacityStream = std::ifstream("/sys/fs/cgroup/dmem.capacity");
    if (capacityStream.is_open()) {
       for (std::string line; std::getline(capacityStream, line); ) {
          auto spacePos = line.find(' ');
          if (spacePos == std::string::npos)
             continue;
          const auto device = line.substr(0, spacePos);
          limit.path = QString::fromStdString(device);

          const auto valueString = line.substr(spacePos + 1);
          unsigned long value = 0;
          const auto result = std::from_chars(valueString.data(), valueString.data() + valueString.size(), value);
          if (result.ec != std::errc{} || result.ptr == valueString.data()) {
              qCWarning(kcgroupsLog) << "Ignoring invalid dmem capacity entry:" << QString::fromStdString(line);
              continue;
          }

          limit.limit = value;
          m_boostedGPUMemoryLimit.push_back(limit);
          limit.limit = 0;
          m_nonBoostedGPUMemoryLimit.push_back(limit);
       }
    }
}

ForegroundBooster::~ForegroundBooster()
{
    clearSystem76ForegroundCgroup();
}

QString ForegroundBooster::system76SchedulerCgroupPath(const QString &cgroup) const
{
    if (cgroup.isEmpty()) {
        return {};
    }

    if (cgroup.startsWith(sysfsCgroupPrefix)) {
        const auto path = cgroup.mid(sysfsCgroupPrefix.size());
        return path.isEmpty() ? QStringLiteral("/") : path;
    }

    return cgroup.startsWith(QLatin1Char('/')) ? cgroup : QStringLiteral("/") + cgroup;
}

void ForegroundBooster::logSystem76SchedulerCallFailure(const QString &method, const QDBusPendingCall &call) const
{
    const QDBusPendingReply<> reply = call;
    if (reply.isError()) {
        qCWarning(kcgroupsLog) << "system76-scheduler" << method << "failed:" << reply.error().name() << reply.error().message();
    }
}

void ForegroundBooster::setSystem76ForegroundCgroup(const QString &cgroup)
{
    const auto schedulerCgroup = system76SchedulerCgroupPath(cgroup);
    if (schedulerCgroup.isEmpty()) {
        clearSystem76ForegroundCgroup();
        return;
    }

    auto systemBus = QDBusConnection::systemBus();
    auto *interface = systemBus.interface();
    if (!interface) {
        qCWarning(kcgroupsLog) << "system76-scheduler SetForegroundCgroup failed: system bus interface unavailable";
        return;
    }

    const QDBusReply<QString> owner = interface->serviceOwner(system76SchedulerService);
    if (!owner.isValid() || owner.value().isEmpty()) {
        qCWarning(kcgroupsLog) << "system76-scheduler SetForegroundCgroup failed: service unavailable" << owner.error().name() << owner.error().message();
        return;
    }

    if (schedulerCgroup == m_system76SchedulerLastCgroup && owner.value() == m_system76SchedulerLastServiceOwner) {
        return;
    }

    auto message = QDBusMessage::createMethodCall(system76SchedulerService,
                                                  system76SchedulerPath,
                                                  system76SchedulerInterface,
                                                  QStringLiteral("SetForegroundCgroup"));
    message << schedulerCgroup;
    const auto *watcher = new QDBusPendingCallWatcher(systemBus.asyncCall(message), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *watcher) {
        logSystem76SchedulerCallFailure(QStringLiteral("SetForegroundCgroup"), *watcher);
        watcher->deleteLater();
    });
    m_system76SchedulerLastCgroup = schedulerCgroup;
    m_system76SchedulerLastServiceOwner = owner.value();
}

void ForegroundBooster::clearSystem76ForegroundCgroup()
{
    if (m_system76SchedulerLastCgroup.isEmpty()) {
        return;
    }

    auto systemBus = QDBusConnection::systemBus();
    auto *interface = systemBus.interface();
    if (!interface) {
        qCWarning(kcgroupsLog) << "system76-scheduler ClearForeground failed: system bus interface unavailable";
        return;
    }

    const QDBusReply<QString> owner = interface->serviceOwner(system76SchedulerService);
    if (!owner.isValid() || owner.value().isEmpty()) {
        qCWarning(kcgroupsLog) << "system76-scheduler ClearForeground failed: service unavailable" << owner.error().name() << owner.error().message();
        m_system76SchedulerLastCgroup.clear();
        m_system76SchedulerLastServiceOwner.clear();
        return;
    }

    const auto message = QDBusMessage::createMethodCall(system76SchedulerService,
                                                        system76SchedulerPath,
                                                        system76SchedulerInterface,
                                                        QStringLiteral("ClearForeground"));
    const auto *watcher = new QDBusPendingCallWatcher(systemBus.asyncCall(message), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *watcher) {
        logSystem76SchedulerCallFailure(QStringLiteral("ClearForeground"), *watcher);
        watcher->deleteLater();
    });
    m_system76SchedulerLastCgroup.clear();
    m_system76SchedulerLastServiceOwner = owner.value();
}

void ForegroundBooster::onWindowRemoved(const QModelIndex &parent, int first, int last)
{
    for (int row = first; row <= last; row++) {
        const auto index = m_tasksModel->index(row, 0, parent);
        const auto pid = m_tasksModel->data(index, AbstractTasksModel::AppPid).toUInt();

        if (m_appsByPid.contains(pid)) {
            const auto app = m_appsByPid.value(pid);
            if (app) {
                qCInfo(kcgroupsLog) << "Removing" << app->id() << "from cache";
            }
            delete app;
            m_appsByPid.remove(pid);
        }
    }
}

void ForegroundBooster::onActiveWindowChanged()
{
    qCInfo(kcgroupsLog) << "Checking active tasks";
    auto activeTaskIndex = m_tasksModel->activeTask();

    const auto hasValidWindowPid = [this](const QModelIndex &index) {
        return index.isValid() && index.data(AbstractTasksModel::IsWindow).toBool()
            && index.data(AbstractTasksModel::AppPid).toUInt() != 0;
    };

    // On some Plasma versions the active task is reported before its PID has
    // been populated. Treat that the same as a non-window and look for the
    // active window entry in the grouped task children instead.
    if (!hasValidWindowPid(activeTaskIndex)) {
       activeTaskIndex = {};
       for (int i = 0; i < m_tasksModel->rowCount(); ++i) {
          const QModelIndex &idx = m_tasksModel->makeModelIndex(i);

          if (idx.data(AbstractTasksModel::IsActive).toBool()) {
             if (hasValidWindowPid(idx)) {
                activeTaskIndex = idx;
                break;
             } else {
                 const auto pid = m_tasksModel->data(idx, AbstractTasksModel::AppPid).toUInt();
                qCInfo(kcgroupsLog) << "No window detected, checking group children:" << pid;
             }
             if (m_tasksModel->groupMode() != TasksModel::GroupDisabled
                 && m_tasksModel->rowCount(idx)) {
                for (int j = 0; j < m_tasksModel->rowCount(idx); ++j) {
                   const QModelIndex &child
                       = m_tasksModel->makeModelIndex(i, j);

                   if (hasValidWindowPid(child)) {
                      activeTaskIndex = child;
                      break;
                   }
                }
                if (activeTaskIndex != QModelIndex{}) {
                   break;
                }
             }
          }
       }
    }

    if (activeTaskIndex == QModelIndex{}) {
       qCInfo(kcgroupsLog) << "No active task found";
       clearSystem76ForegroundCgroup();
       return;
    }

    const auto appid = m_tasksModel->data(activeTaskIndex, AbstractTasksModel::AppId).toString();
    const auto pid = m_tasksModel->data(activeTaskIndex, AbstractTasksModel::AppPid).toUInt();
    const auto isWindow = m_tasksModel->data(activeTaskIndex, AbstractTasksModel::IsWindow).toBool();

    qCInfo(kcgroupsLog) << "Focused task:" << appid << "pid:" << pid;

    if (!isWindow || pid == 0) {
        qCInfo(kcgroupsLog) << "Not a window:" << pid;
        clearSystem76ForegroundCgroup();

        return;
    }

    if (m_currentPid != 0 && pid == m_currentPid) {
        qCInfo(kcgroupsLog) << "Same pid:" << appid;
        const auto currentApp = m_appsByPid.value(pid);
        if (currentApp != nullptr) {
            setSystem76ForegroundCgroup(currentApp->cgroup());
        } else {
            clearSystem76ForegroundCgroup();
        }
        return;
    }

    const auto prevApp = m_appsByPid.value(m_currentPid);
    qCInfo(kcgroupsLog) << "Switching from" << m_currentAppid << "to" << appid;

    KApplicationScope *currentApp;

    if (m_appsByPid.contains(pid)) {
        currentApp = m_appsByPid[pid];
        if (currentApp == nullptr) {
            qCInfo(kcgroupsLog) << "Previous unmanaged app focused:" << appid << pid;
        } else {
            qCInfo(kcgroupsLog) << "Previous systemd app focused:" << currentApp->id() << appid << pid;
        }
    } else {
        qCInfo(kcgroupsLog) << "New window focused:" << appid << pid;
        currentApp = KApplicationScope::fromPid(pid, this);
        m_appsByPid[pid] = currentApp;
        if (currentApp == nullptr) {
            qCInfo(kcgroupsLog) << "This new window is not managed by systemd";
        } else {
            connect(currentApp, &KApplicationScope::cgroupChanged, this, [this, currentApp](const QString &cgroup) {
                if (m_appsByPid.value(m_currentPid) == currentApp) {
                    setSystem76ForegroundCgroup(cgroup);
                }
            });
        }
    }

    if (currentApp != nullptr) {
        setSystem76ForegroundCgroup(currentApp->cgroup());
    } else {
        clearSystem76ForegroundCgroup();
    }

    if (prevApp != currentApp) {
        if (prevApp != nullptr) {
            prevApp->setDeviceMemoryLow(m_nonBoostedGPUMemoryLimit);
        }
        if (currentApp != nullptr) {
            currentApp->setDeviceMemoryLow(m_boostedGPUMemoryLimit);
        }
    } else {
        qCInfo(kcgroupsLog) << "Changed to different window of same app";
    }
    m_currentPid = pid;
    m_currentAppid = appid;
}
