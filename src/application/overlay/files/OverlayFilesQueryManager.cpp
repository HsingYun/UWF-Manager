// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/overlay/files/OverlayFilesQueryManager.h"

#include <QFutureWatcher>
#include <QPointer>
#include <QThread>
#include <atomic>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include "application/overlay/files/OverlayFilesFailure.h"
#include "domain/uwf/contracts/Types.h"
#include "foundation/logging/Log.h"

namespace uwf::app {
struct OverlayFilesQueryManager::Observer {
  QPointer<QObject> receiver;
  Completion completion;
  std::weak_ptr<std::atomic_bool> delivery;
  std::atomic_bool active{true};
};
struct OverlayFilesQueryManager::Job {
  QString volume;
  std::chrono::steady_clock::time_point startedAt = std::chrono::steady_clock::now();
  std::vector<std::weak_ptr<Observer>> observers;
  // Losing the completion channel does not establish provider quiescence.
  // Keep that failure as the same-volume admission barrier.
  std::optional<Result> unresolved;
};

OverlayFilesQueryManager::Subscription::Subscription(std::shared_ptr<Observer> observer) : m_observer(std::move(observer)) {}
OverlayFilesQueryManager::Subscription::Subscription(Subscription&& other) noexcept = default;
OverlayFilesQueryManager::Subscription& OverlayFilesQueryManager::Subscription::operator=(Subscription&& other) noexcept {
  if (this != &other) {
    cancel();
    m_observer = std::move(other.m_observer);
  }
  return *this;
}
OverlayFilesQueryManager::Subscription::~Subscription() { cancel(); }
void OverlayFilesQueryManager::Subscription::cancel() noexcept {
  if (m_observer) m_observer->active = false;
  m_observer.reset();
}

OverlayFilesQueryManager::OverlayFilesQueryManager(OverlayFileLoader loader, QObject* parent) : QObject(parent), m_loader(std::move(loader)) {
  if (!m_loader) throw std::invalid_argument("An overlay enumeration loader is required");
}
OverlayFilesQueryManager::~OverlayFilesQueryManager() { shutdown(); }
void OverlayFilesQueryManager::shutdown() noexcept {
  m_closed = true;
  *m_delivery = false;
  m_shutdown.request_stop();
  m_pending.clear();
  m_activeCount = 0;
  for (const auto& [volume, job] : m_jobs) {
    (void)volume;
    for (const auto& weak : job->observers)
      if (const auto observer = weak.lock()) observer->active = false;
  }
  m_jobs.clear();
}

OverlayFilesQueryManager::Subscription OverlayFilesQueryManager::subscribe(const QString& volumeGuid, QObject* receiver, Completion completion) {
  if (QThread::currentThread() != thread() || !receiver || receiver->thread() != thread())
    throw std::invalid_argument("Overlay enumeration subscriptions require a receiver on the manager thread");
  if (m_closed) throw std::logic_error("The overlay enumeration manager has shut down");
  if (!completion) throw std::invalid_argument("An overlay enumeration completion callback is required");
  const auto identity = compat::parseVolumeId(volumeGuid.toStdString());
  if (!identity) throw std::invalid_argument("Overlay enumeration requires a complete volume GUID");
  const auto volume = QString::fromStdString(*identity);
  auto observer = std::make_shared<Observer>();
  observer->receiver = receiver;
  observer->completion = std::move(completion);
  observer->delivery = m_delivery;
  if (const auto existing = m_jobs.find(volume); existing != m_jobs.end()) {
    const auto& job = existing->second;
    if (job->unresolved) {
      deliver(observer, *job->unresolved);
      return Subscription(std::move(observer));
    }
    std::erase_if(job->observers, [](const auto& value) {
      const auto prior = value.lock();
      return !prior || !prior->active || !prior->receiver;
    });
    job->observers.push_back(observer);
    return Subscription(std::move(observer));
  }
  auto job = std::make_shared<Job>();
  job->volume = volume;
  job->observers.push_back(observer);
  m_jobs.emplace(volume, job);
  if (m_activeCount < kMaxConcurrentQueries) {
    try {
      launch(job);
    } catch (...) {
      m_jobs.erase(volume);
      throw;
    }
  } else {
    m_pending.push_back(job);
  }
  return Subscription(std::move(observer));
}

void OverlayFilesQueryManager::launch(const std::shared_ptr<Job>& job) {
  job->startedAt = std::chrono::steady_clock::now();
  UWF_LOG_I("overlay-files") << "enumeration started: volume=" << job->volume.toStdString();
  QFutureWatcher<Result>* watcher = nullptr;
  bool active = false;
  try {
    watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, job] {
      watcher->deleteLater();
      finish(job, takeBackgroundOutcome(watcher->future()));
    });
    auto future =
        launchBackground([loader = m_loader, volume = job->volume](
                             const std::stop_token stop) -> Entries { return std::make_shared<const QVector<OverlayFileEntry>>(loader(volume, stop)); },
                         m_shutdown.get_token());
    ++m_activeCount;
    active = true;
    watcher->setFuture(std::move(future));
  } catch (...) {
    if (active) --m_activeCount;
    delete watcher;
    throw;
  }
}

void OverlayFilesQueryManager::drainPending() {
  while (!m_closed && m_activeCount < kMaxConcurrentQueries && !m_pending.empty()) {
    auto job = std::move(m_pending.front());
    m_pending.pop_front();
    std::erase_if(job->observers, [](const auto& value) {
      const auto prior = value.lock();
      return !prior || !prior->active || !prior->receiver;
    });
    if (job->observers.empty()) {
      if (const auto existing = m_jobs.find(job->volume); existing != m_jobs.end() && existing->second == job) m_jobs.erase(existing);
      continue;
    }
    try {
      launch(job);
    } catch (...) {
      const auto failure = std::current_exception();
      const auto classified = classifyOverlayFilesFailure(failure);
      {
        LogStream log('E', "overlay-files");
        log << "enumeration failed: volume=" << job->volume.toStdString() << " uncertain=false elapsedMs=0 error=";
        logQuoted(log, classified.detail.isEmpty() ? std::string("unexpected overlay enumeration error") : classified.detail.toStdString());
      }
      if (const auto existing = m_jobs.find(job->volume); existing != m_jobs.end() && existing->second == job) m_jobs.erase(existing);
      for (const auto& weak : job->observers)
        if (const auto observer = weak.lock()) deliver(observer, failure);
      job->observers.clear();
    }
  }
}

void OverlayFilesQueryManager::deliver(const std::shared_ptr<Observer>& observer, Result result) {
  if (!observer->active || !observer->receiver) return;
  QMetaObject::invokeMethod(
      observer->receiver,
      [weak = std::weak_ptr(observer), result = std::move(result)]() mutable {
        const auto current = weak.lock();
        const auto delivery = current ? current->delivery.lock() : nullptr;
        if (current && delivery && *delivery && current->active && current->receiver) {
          // One terminal result per subscription. A callback may detach itself
          // or subscribe again without invalidating its currently executing copy.
          current->active = false;
          auto completion = std::move(current->completion);
          completion(std::move(result));
        }
      },
      Qt::QueuedConnection);
}

void OverlayFilesQueryManager::finish(const std::shared_ptr<Job>& job, Result result) {
  if (m_closed) return;
  if (m_activeCount > 0) --m_activeCount;
  const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - job->startedAt).count();
  bool unknown = false;
  if (const auto* failure = std::get_if<std::exception_ptr>(&result)) {
    const auto classified = classifyOverlayFilesFailure(*failure);
    unknown = classified.kind == OverlayFilesFailure::Kind::CompletionUnknown;
    if (classified.kind == OverlayFilesFailure::Kind::Canceled) {
      UWF_LOG_I("overlay-files") << "enumeration canceled: volume=" << job->volume.toStdString() << " elapsedMs=" << elapsedMs;
    } else {
      LogStream log('E', "overlay-files");
      log << "enumeration failed: volume=" << job->volume.toStdString() << " uncertain=" << unknown << " elapsedMs=" << elapsedMs << " error=";
      logQuoted(log, classified.detail.isEmpty() ? std::string("unexpected overlay enumeration error") : classified.detail.toStdString());
    }
  } else if (const auto* entries = std::get_if<Entries>(&result)) {
    UWF_LOG_I("overlay-files") << "enumeration completed: volume=" << job->volume.toStdString() << " entries=" << (*entries ? (*entries)->size() : 0)
                               << " elapsedMs=" << elapsedMs;
  }
  if (unknown)
    job->unresolved = result;
  else
    m_jobs.erase(job->volume);
  for (const auto& weak : job->observers)
    if (const auto observer = weak.lock()) deliver(observer, result);
  job->observers.clear();
  drainPending();
}
}  // namespace uwf::app
