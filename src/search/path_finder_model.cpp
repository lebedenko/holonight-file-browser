#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRunnable>

#include <HolonightFileBrowser/search/path_finder_model.h>
#include <HolonightFileBrowser/search/path_index_store.h>
#include <HolonightFileBrowser/search/path_scanner.h>
#include <algorithm>

using HolonightSearch::Field;
using HolonightSearch::Index;
using HolonightSearch::Record;

namespace {
QString sourceName(bool directory) { return directory ? QStringLiteral("directories") : QStringLiteral("files"); }

struct RecordBatches {
  QVector<Record> files;
  QVector<Record> directories;
};

RecordBatches recordsForPaths(QVector<PathCandidate> ready) {
  RecordBatches batches;
  batches.files.reserve(ready.size());
  batches.directories.reserve(ready.size());
  for (PathCandidate& candidate : ready) {
    QVector<Field> fields;
    fields.reserve(2);
    fields.append({
        .name = QStringLiteral("name"),
        .text = candidate.relative_path.mid(candidate.relative_path.lastIndexOf(u'/') + 1),
        .weight = 0,
    });
    fields.append({.name = QStringLiteral("path"), .text = std::move(candidate.relative_path), .weight = 0});
    const auto native = candidate.native_path.isEmpty() ? QFile::encodeName(candidate.path) : candidate.native_path;
    Record record{
        .id = QString::fromLatin1(native), .fields = std::move(fields), .boost = 0, .file = !candidate.directory};
    (candidate.directory ? batches.directories : batches.files).append(std::move(record));
  }
  return batches;
}
}  // namespace

BrowserPathFinderModel::BrowserPathFinderModel(QObject* parent) : BrowserPathFinderModel(scanPaths, parent) {
  check_root_ = true;
}

BrowserPathFinderModel::BrowserPathFinderModel(PathScanFunction scanner, QObject* parent)
    : QAbstractListModel(parent), scanner_(std::move(scanner)) {
  clock_ = [] { return QDateTime::currentMSecsSinceEpoch(); };
  QStringList diagnostics;
  policy_ = SearchExclusionPolicy::compile(SearchExclusions(), diagnostics);
  pool_.setMaxThreadCount(1);
  rank_pool_.setMaxThreadCount(1);
  refresh_timer_.setSingleShot(true);
  invalidation_timer_.setSingleShot(true);
  invalidation_timer_.setInterval(250);
  connect(&refresh_timer_, &QTimer::timeout, this, &BrowserPathFinderModel::refreshIfNeeded);
  connect(&invalidation_timer_, &QTimer::timeout, this, &BrowserPathFinderModel::refreshIfNeeded);
  shutdown_timer_.setInterval(10);
  connect(&shutdown_timer_, &QTimer::timeout, this, [this] {
    if (pool_.waitForDone(0) && rank_pool_.waitForDone(0)) {
      shutdown_timer_.stop();
      emit shutdownFinished();
    }
  });
  rank_timer_.setSingleShot(true);
  rank_timer_.setInterval(50);
  connect(&rank_timer_, &QTimer::timeout, this, &BrowserPathFinderModel::rank);
}

BrowserPathFinderModel::~BrowserPathFinderModel() {
  if (scan_cancel_) {
    scan_cancel_->store(true);
  }
  if (rank_cancel_) {
    rank_cancel_->store(true);
  }
  pool_.waitForDone();
  rank_pool_.waitForDone();
}

QString BrowserPathFinderModel::homePath() { return QDir::homePath(); }

int BrowserPathFinderModel::rowCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QByteArray BrowserPathFinderModel::nativePathAt(int row) const {
  return row >= 0 && row < rows_.size() ? rows_[row].native_path : QByteArray{};
}

QVariant BrowserPathFinderModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size()) {
    return {};
  }
  const auto& row = rows_[index.row()];
  switch (role) {
    case PathRole:
      return row.path;
    case RelativePathRole:
      return row.relative_path;
    case DirectoryRole:
      return row.directory;
    case PositionsRole:
      return QVariant::fromValue(row.positions);
    default:
      return {};
  }
}

QHash<int, QByteArray> BrowserPathFinderModel::roleNames() const {
  return {
      {PathRole, "path"},
      {RelativePathRole, "relativePath"},
      {DirectoryRole, "directory"},
      {PositionsRole, "positions"},
  };
}

QString BrowserPathFinderModel::pathAt(int row) const {
  return row >= 0 && row < rows_.size() ? rows_[row].path : QString{};
}

bool BrowserPathFinderModel::isDirectoryAt(int row) const {
  return row >= 0 && row < rows_.size() && rows_[row].directory;
}

void BrowserPathFinderModel::reportMissing(const QString& path) {
  QSet<QByteArray> paths{QFile::encodeName(path)};
  for (const auto& row : rows_) {
    if (row.path == path) {
      paths.insert(row.native_path);
    }
  }
  reportMissingPaths(paths, path);
}

void BrowserPathFinderModel::reportMissingNative(const QByteArray& path) {
  reportMissingPaths({path}, QFile::decodeName(path));
}

void BrowserPathFinderModel::reportMissingPaths(const QSet<QByteArray>& paths, const QString& display) {
  auto& entry = touchCache(stateKey(root_path_, include_hidden_));
  entry.missing.unite(paths);
  if (!entry.incomplete) {
    error_ = tr("Selected result no longer exists. Search again.");
  }
  if (rank_cancel_) {
    rank_cancel_->store(true);
  }
  ++rank_serial_;
  invalidatePaths({display});
  rank_timer_.start(0);
  emit stateChanged();
}

void BrowserPathFinderModel::start(const QString& rootPath, bool directoriesOnly) {
  if (shutting_down_) {
    return;
  }
  reloadSearchSettings();
  active_ = true;
  directories_only_ = directoriesOnly;
  query_.clear();
  setRoot(rootPath);
}

void BrowserPathFinderModel::stop() {
  active_ = false;
  if (rank_cancel_) {
    rank_cancel_->store(true);
  }
  ++rank_serial_;
  rank_timer_.stop();
  refresh_timer_.stop();
  invalidation_timer_.stop();
  scanning_ = false;
  emit stateChanged();
}

QString BrowserPathFinderModel::stateKey(const QString& root, bool hidden) {
  return (hidden ? QStringLiteral("h:") : QStringLiteral("v:")) + root;
}

BrowserPathFinderModel::CachedIndex& BrowserPathFinderModel::touchCache(const QString& key) {
  constexpr int capacity = 4;
  recency_.removeAll(key);
  recency_.prepend(key);
  if (recency_.size() > capacity) {
    const auto selected = stateKey(root_path_, include_hidden_);
    const auto victim = recency_.last() == selected ? recency_.size() - 2 : recency_.size() - 1;
    cache_.remove(recency_.takeAt(victim));
  }
  return cache_[key];
}

void BrowserPathFinderModel::setRoot(const QString& rootPath) {
  if (shutting_down_) {
    return;
  }
  if (rank_cancel_) {
    rank_cancel_->store(true);
  }
  ++rank_serial_;
  root_path_ = QDir::cleanPath(QDir(rootPath).absolutePath());
  const auto key = stateKey(root_path_, include_hidden_);
  const bool warmingHome = warming_ && job_root_ == homePath() && !job_hidden_;
  if (job_running_ && !scan_cancel_->load() && (root_path_ != job_root_ || include_hidden_ != job_hidden_) &&
      !warmingHome) {
    scan_cancel_->store(true);
    ++scan_serial_;
  }
  error_.clear();
  std::shared_ptr<Index> cached;
  if (cache_.contains(key)) {
    const auto& entry = touchCache(key);
    cached = entry.index;
    if (entry.incomplete) {
      error_ = tr("Search incomplete. Some folders could not be read.");
    }
  }
  indexed_count_ = cached ? static_cast<int>(cached->size()) : 0;
  const auto selection = ++selection_serial_;
  if (cached && check_root_ && active_) {
    checkSelectedRoot(selection);
  }
  replaceRows({});
  rank_timer_.start(0);
  refreshIfNeeded();
}

void BrowserPathFinderModel::setClock(std::function<qint64()> clock) { clock_ = std::move(clock); }

void BrowserPathFinderModel::checkSelectedRoot(quint64 selection) {
  const auto root = root_path_;
  const auto hidden = include_hidden_;
  rank_pool_.start(QRunnable::create([this, root, hidden, selection] {
    const QFileInfo info(root);
    if (info.isDir() && info.isReadable()) {
      return;
    }
    QMetaObject::invokeMethod(this, [this, root, hidden, selection] { clearUnavailableRoot(root, hidden, selection); });
  }));
}

void BrowserPathFinderModel::clearUnavailableRoot(const QString& root, bool hidden, quint64 selection) {
  if (!active_ || shutting_down_ || selection != selection_serial_) {
    return;
  }
  if (job_running_ && job_root_ == root && job_hidden_ == hidden) {
    scan_cancel_->store(true);
    ++scan_serial_;
  }
  cache_.remove(stateKey(root, hidden));
  finishScan(root, scan_serial_, hidden, {}, false);
}

void BrowserPathFinderModel::setRefreshInterval(int milliseconds) { refresh_interval_ = std::max(1, milliseconds); }

void BrowserPathFinderModel::warmUp() {
  if (warmed_ || shutting_down_) {
    return;
  }
  reloadSearchSettings();
  warmed_ = true;
  warming_ = true;
  if (active_) {
    refreshIfNeeded();
  } else {
    scheduleWork();
  }
}

void BrowserPathFinderModel::shutdown() {
  if (shutting_down_) {
    return;
  }
  stop();
  shutting_down_ = true;
  if (scan_cancel_) {
    scan_cancel_->store(true);
  }
  ++scan_serial_;
  warming_ = false;
  shutdown_timer_.start();
}

void BrowserPathFinderModel::invalidatePaths(const QStringList& paths) {
  if (shutting_down_) {
    return;
  }
  auto overlaps = [&](const QString& root) {
    for (const auto& path : paths) {
      const auto clean = QDir::cleanPath(QDir(path).absolutePath());
      auto within = [](const QString& child, const QString& parent) {
        return child == parent || child.startsWith(parent == QStringLiteral("/") ? parent : parent + u'/');
      };
      if (within(clean, root) || within(root, clean)) {
        return true;
      }
    }
    return false;
  };
  for (auto it = cache_.begin(); it != cache_.end(); ++it) {
    if (overlaps(it.key().mid(2))) {
      it->dirty = true;
    }
  }
  if (job_running_ && overlaps(job_root_)) {
    scan_cancel_->store(true);
    ++scan_serial_;
  }
  if (overlaps(homePath())) {
    const auto path = cache_path_;
    pool_.start(QRunnable::create([path] {
      if (QFile::exists(path) && !QFile::remove(path)) {
        qWarning() << "Cannot invalidate Files search cache:" << path;
      }
    }));
  }
  if (active_ && overlaps(root_path_)) {
    invalidation_timer_.start();
  }
}

void BrowserPathFinderModel::refreshIfNeeded() {
  if (!active_ || shutting_down_) {
    return;
  }
  const auto key = stateKey(root_path_, include_hidden_);
  const auto state = cache_.constFind(key);
  const bool running =
      job_running_ && job_root_ == root_path_ && job_hidden_ == include_hidden_ && !scan_cancel_->load();
  const auto age = state == cache_.cend()
                       ? 0
                       : std::max<qint64>(0, clock_() - (state->incomplete ? state->failed : state->completed));
  const bool due = state == cache_.cend() || state->dirty || age >= refresh_interval_;
  scanning_ = running || due;
  if (due) {
    refresh_timer_.stop();
    if (job_running_ && !running && !scan_cancel_->load()) {
      scan_cancel_->store(true);
      ++scan_serial_;
    }
  } else {
    refresh_timer_.start(static_cast<int>(refresh_interval_ - age));
  }
  scheduleWork();
  emit stateChanged();
}

void BrowserPathFinderModel::setIncludeHidden(bool includeHidden) {
  if (include_hidden_ == includeHidden) {
    return;
  }
  include_hidden_ = includeHidden;
  if (!root_path_.isEmpty()) {
    setRoot(root_path_);
  } else {
    emit stateChanged();
  }
}

void BrowserPathFinderModel::setQuery(const QString& query) {
  if (query_ == query) {
    return;
  }
  query_ = query;
  if (!cache_.value(stateKey(root_path_, include_hidden_)).incomplete) {
    error_.clear();
  }
  if (rank_cancel_) {
    rank_cancel_->store(true);
  }
  ++rank_serial_;
  rank_timer_.start(0);
  emit stateChanged();
}

void BrowserPathFinderModel::scheduleWork() {
  if (shutting_down_ || job_running_ || invalidation_timer_.isActive()) {
    return;
  }
  // Recompute foreground demand on worker completion. Only warmup survives a selection change.
  if (active_ && scanning_) {
    launchScan(root_path_, include_hidden_);
  } else if (warming_) {
    launchScan(homePath(), false);
  }
}

void BrowserPathFinderModel::launchScan(const QString& root, bool includeHidden) {
  const auto serial = ++scan_serial_;
  job_running_ = true;
  job_root_ = root;
  job_hidden_ = includeHidden;
  auto cancel = std::make_shared<std::atomic_bool>(false);
  scan_cancel_ = cancel;
  const auto policy = policy_;
  const bool persistent = !cache_path_.isEmpty() && root == homePath() && !includeHidden;
  const bool load = persistent && !cache_.value(stateKey(root, false)).complete;
  const auto cachePath = cache_path_;
  pool_.start(QRunnable::create([this, root, serial, includeHidden, cancel, policy, persistent, load, cachePath] {
    runScan(root, serial, includeHidden, cancel, policy, persistent, load, cachePath);
  }));
}

void BrowserPathFinderModel::loadSnapshot(const QString& root, quint64 serial, const SearchExclusionPolicy& policy,
                                          const std::shared_ptr<std::atomic_bool>& cancel, const QString& cachePath) {
  auto restored = std::make_shared<Index>();
  qint64 completed = 0;
  const bool valid = BrowserPathIndexStore::load(
      cachePath, root, policy.fingerprint(), *cancel,
      [restored](QVector<PathCandidate> ready) {
        auto batches = recordsForPaths(std::move(ready));
        restored->append(sourceName(false), std::move(batches.files));
        restored->append(sourceName(true), std::move(batches.directories));
      },
      completed);
  if (valid) {
    QMetaObject::invokeMethod(this, [this, root, serial, restored, completed] {
      if (serial != scan_serial_ || shutting_down_) {
        return;
      }
      auto& entry = touchCache(stateKey(root, false));
      entry.index = restored;
      entry.complete = true;
      entry.completed = completed;
      if (active_ && root_path_ == root && !include_hidden_) {
        indexed_count_ = static_cast<int>(restored->size());
        emit stateChanged();
        rank_timer_.start(0);
      }
    });
  }
}

void BrowserPathFinderModel::runScan(const QString& root, quint64 serial, bool includeHidden,
                                     const std::shared_ptr<std::atomic_bool>& cancel,
                                     const SearchExclusionPolicy& policy, bool persistent, bool load,
                                     const QString& cachePath) {
  if (load) {
    loadSnapshot(root, serial, policy, cancel, cachePath);
  }
  auto index = std::make_shared<Index>();
  std::unique_ptr<BrowserPathIndexStore> store;
  if (persistent && !cancel->load()) {
    store = std::make_unique<BrowserPathIndexStore>(cachePath, root, policy.fingerprint());
  }
  const bool available =
      !cancel->load() && scanner_(root, includeHidden, policy, *cancel,
                                  [this, root, serial, includeHidden, index, &store](QVector<PathCandidate> ready) {
                                    if (store) {
                                      store->append(ready);
                                    }
                                    auto batches = recordsForPaths(std::move(ready));
                                    index->append(sourceName(false), std::move(batches.files));
                                    index->append(sourceName(true), std::move(batches.directories));
                                    QMetaObject::invokeMethod(this, [this, root, serial, includeHidden, index] {
                                      publishScanBatch(root, serial, includeHidden, index);
                                    });
                                  });
  if (store && available && !cancel->load()) {
    store->commit(QDateTime::currentMSecsSinceEpoch(), *cancel);
  }
  QMetaObject::invokeMethod(this, [this, root, serial, includeHidden, index, available, cancel] {
    job_running_ = false;
    if (!cancel->load()) {
      finishScan(root, serial, includeHidden, index, available);
    }
    if (active_ && !invalidation_timer_.isActive()) {
      refreshIfNeeded();
    } else {
      scheduleWork();
    }
  });
}

void BrowserPathFinderModel::publishScanBatch(const QString& root, quint64 serial, bool includeHidden,
                                              const std::shared_ptr<Index>& index) {
  if (serial != scan_serial_ || shutting_down_) {
    return;
  }
  auto& entry = touchCache(stateKey(root, includeHidden));
  if (entry.complete) {
    return;
  }
  entry.index = index;
  if (active_ && root == root_path_ && includeHidden == include_hidden_) {
    indexed_count_ = static_cast<int>(index->size());
    if (!rank_timer_.isActive()) {
      rank_timer_.start();
    }
    emit stateChanged();
  }
}

void BrowserPathFinderModel::finishScan(const QString& root, quint64 serial, bool includeHidden,
                                        const std::shared_ptr<Index>& index, bool available) {
  if (serial != scan_serial_ || shutting_down_) {
    return;
  }
  auto& entry = touchCache(stateKey(root, includeHidden));
  entry.dirty = false;
  entry.incomplete = !available;
  if (available) {
    entry.index = index;
    entry.complete = true;
    entry.completed = clock_();
    entry.missing.clear();
  } else {
    entry.failed = clock_();
    if (!entry.complete && index) {
      entry.index = index;
    }
  }
  if (root == homePath() && !includeHidden) {
    warming_ = false;
  }
  if (active_ && root == root_path_ && includeHidden == include_hidden_) {
    error_ = available ? QString{} : tr("Search incomplete. Some folders could not be read.");
    scanning_ = false;
    indexed_count_ = entry.index ? static_cast<int>(entry.index->size()) : 0;
    if (rank_cancel_) {
      rank_cancel_->store(true);
    }
    ++rank_serial_;
    rank_timer_.start(0);
    refresh_timer_.start(refresh_interval_);
    emit stateChanged();
  }
}

void BrowserPathFinderModel::rank() {
  if (!active_ || shutting_down_) {
    return;
  }
  if (rank_cancel_) {
    rank_cancel_->store(true);
  }
  auto cancel = std::make_shared<std::atomic_bool>(false);
  rank_cancel_ = cancel;
  const auto serial = ++rank_serial_;
  const auto entry = cache_.value(stateKey(root_path_, include_hidden_));
  const auto index = entry.index;
  const auto root = root_path_;
  const auto query = query_;
  const bool directoriesOnly = directories_only_;
  const auto missing = entry.missing;
  if (!index || query.trimmed().isEmpty()) {
    replaceRows({});
    return;
  }
  const int limit = result_limit_;
  std::shared_ptr<const HolonightSearch::Boosts> boosts;
  if (boost_provider_) {
    boosts = std::make_shared<const HolonightSearch::Boosts>(boost_provider_(query));
  }
  rank_pool_.start(
      QRunnable::create([this, serial, cancel, index, root, query, directoriesOnly, missing, limit, boosts] {
        const auto hits = index->search(query, {
                                                   .limit = limit + 16,
                                                   .profile = HolonightSearch::Profile::Path,
                                                   .cancelled = cancel.get(),
                                                   .source = sourceName(directoriesOnly),
                                                   .boosts = boosts,
                                               });
        if (cancel->load()) {
          return;
        }
        auto ranked = rowsForHits(hits, root, directoriesOnly, missing, limit);
        QMetaObject::invokeMethod(this, [this, serial, ranked = std::move(ranked)] {
          if (serial == rank_serial_) {
            replaceRows(ranked);
          }
        });
      }));
}

QVector<BrowserPathFinderModel::Row> BrowserPathFinderModel::rowsForHits(const QVector<HolonightSearch::Result>& hits,
                                                                         const QString& root, bool directoriesOnly,
                                                                         const QSet<QByteArray>& missing, int limit) {
  QVector<Row> ranked;
  ranked.reserve(std::min(limit, static_cast<int>(hits.size())));
  const QDir rootDirectory(root);
  for (const auto& hit : hits) {
    const auto native = hit.id.toLatin1();
    const auto display = QFile::decodeName(native);
    if (missing.contains(native)) {
      continue;
    }
    Row row;
    row.path = display;
    row.native_path = native;
    row.relative_path = rootDirectory.relativeFilePath(display);
    row.directory = directoriesOnly;
    const int basenameStart = static_cast<int>(row.relative_path.lastIndexOf(u'/') + 1);
    for (const auto& highlight : hit.highlights) {
      for (const int position : highlight.positions) {
        row.positions.append(position + (highlight.field == QStringLiteral("name") ? basenameStart : 0));
      }
    }
    std::ranges::sort(row.positions);
    const auto duplicates = std::ranges::unique(row.positions);
    row.positions.erase(duplicates.begin(), duplicates.end());
    ranked.append(std::move(row));
    if (ranked.size() == limit) {
      break;
    }
  }
  return ranked;
}

void BrowserPathFinderModel::replaceRows(QVector<Row> rows) {
  beginResetModel();
  published_query_ = query_;
  rows_ = std::move(rows);
  endResetModel();
}

void BrowserPathFinderModel::reloadSearchSettings() {
  const auto config = configuration_loader_ ? configuration_loader_() : SearchConfiguration{};
  QStringList diagnostics = config.diagnostics;
  if (config.valid) {
    const auto policy = SearchExclusionPolicy::compile(config.exclusions, diagnostics);
    if (!(policy == policy_)) {
      if (scan_cancel_) {
        scan_cancel_->store(true);
      }
      if (rank_cancel_) {
        rank_cancel_->store(true);
      }
      ++scan_serial_;
      ++rank_serial_;
      cache_.clear();
      recency_.clear();
      if (policy_loaded_) {
        const auto path = cache_path_;
        pool_.start(QRunnable::create([path] {
          if (QFile::exists(path) && !QFile::remove(path)) {
            qWarning() << "Cannot invalidate Files search cache:" << path;
          }
        }));
      }
      policy_ = policy;
    }
  }
  policy_loaded_ = true;
  config_error_ = diagnostics.join(u'\n');
}
