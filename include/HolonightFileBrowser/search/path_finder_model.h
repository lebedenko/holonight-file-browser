#pragma once

#include <QAbstractListModel>
#include <QHash>
#include <QSet>
#include <QThreadPool>
#include <QTimer>

#include <HolonightFileBrowser/search/path_scanner.h>
#include <atomic>
#include <cstdint>
#include <holonight/search/index.h>
#include <memory>

struct SearchConfiguration {
  SearchExclusions exclusions;
  QStringList diagnostics;
  bool valid = true;
};

class BrowserPathFinderModel : public QAbstractListModel {
  Q_OBJECT
  Q_PROPERTY(QString rootPath READ rootPath NOTIFY stateChanged)
  Q_PROPERTY(QString homePath READ homePath CONSTANT)
  Q_PROPERTY(QString query READ query NOTIFY stateChanged)
  Q_PROPERTY(bool directoriesOnly READ directoriesOnly NOTIFY stateChanged)
  Q_PROPERTY(bool includeHidden READ includeHidden NOTIFY stateChanged)
  Q_PROPERTY(bool scanning READ scanning NOTIFY stateChanged)
  Q_PROPERTY(int indexedCount READ indexedCount NOTIFY stateChanged)
  Q_PROPERTY(QString error READ error NOTIFY stateChanged)
 public:
  // Qt model roles/QML properties require implicit integer conversion.
  // NOLINTNEXTLINE(cppcoreguidelines-use-enum-class)
  enum Role : std::uint16_t { PathRole = Qt::UserRole + 1, RelativePathRole, DirectoryRole, PositionsRole };
  explicit BrowserPathFinderModel(QObject* parent = nullptr);
  explicit BrowserPathFinderModel(PathScanFunction scanner, QObject* parent = nullptr);
  ~BrowserPathFinderModel() override;
  BrowserPathFinderModel(const BrowserPathFinderModel&) = delete;
  BrowserPathFinderModel& operator=(const BrowserPathFinderModel&) = delete;
  BrowserPathFinderModel(BrowserPathFinderModel&&) = delete;
  BrowserPathFinderModel& operator=(BrowserPathFinderModel&&) = delete;
  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;
  [[nodiscard]] QString rootPath() const { return root_path_; }
  static QString homePath();
  [[nodiscard]] QString query() const { return query_; }
  [[nodiscard]] bool directoriesOnly() const { return directories_only_; }
  [[nodiscard]] bool includeHidden() const { return include_hidden_; }
  [[nodiscard]] bool scanning() const { return scanning_; }
  [[nodiscard]] int indexedCount() const { return indexed_count_; }
  [[nodiscard]] QString error() const {
    return config_error_.isEmpty() ? error_ : config_error_ + (error_.isEmpty() ? QString{} : u'\n' + error_);
  }
  Q_INVOKABLE void start(const QString& rootPath, bool directoriesOnly);
  Q_INVOKABLE void setRoot(const QString& rootPath);
  Q_INVOKABLE void setQuery(const QString& query);
  Q_INVOKABLE void setIncludeHidden(bool includeHidden);
  Q_INVOKABLE void stop();
  Q_INVOKABLE [[nodiscard]] QString pathAt(int row) const;
  Q_INVOKABLE [[nodiscard]] QByteArray nativePathAt(int row) const;
  Q_INVOKABLE [[nodiscard]] bool isDirectoryAt(int row) const;
  void warmUp();
  void setConfigurationLoader(std::function<SearchConfiguration()> loader) {
    configuration_loader_ = std::move(loader);
  }
  void setBoostProvider(std::function<HolonightSearch::Boosts(const QString&)> provider) {
    boost_provider_ = std::move(provider);
  }
  [[nodiscard]] QString publishedQuery() const { return published_query_; }
  void setCachePath(QString path) { cache_path_ = std::move(path); }
  void setResultLimit(int limit) { result_limit_ = std::max(1, limit); }
  void invalidatePaths(const QStringList& paths);
  void shutdown();
  void setClock(std::function<qint64()> clock);
  // Injectable clock/interval for deterministic freshness tests.
  void setRefreshInterval(int milliseconds);
  void reportMissing(const QString& path);
  Q_INVOKABLE void reportMissingNative(const QByteArray& path);
 signals:
  void stateChanged();
  void shutdownFinished();

 private:
  struct Row {
    QString path;
    QByteArray native_path;
    QString relative_path;
    bool directory = false;
    QList<int> positions;
  };
  void reloadSearchSettings();
  void launchScan(const QString& root, bool hidden);
  void scheduleWork();
  void refreshIfNeeded();
  struct CachedIndex {
    std::shared_ptr<HolonightSearch::Index> index;
    QSet<QByteArray> missing;
    qint64 completed = 0;
    qint64 failed = 0;
    bool complete = false;
    bool dirty = true;
    bool incomplete = false;
  };
  CachedIndex& touchCache(const QString& key);
  void reportMissingPaths(const QSet<QByteArray>& paths, const QString& display);
  static QString stateKey(const QString& root, bool hidden);
  void checkSelectedRoot(quint64 selection);
  void clearUnavailableRoot(const QString& root, bool hidden, quint64 selection);
  void loadSnapshot(const QString& root, quint64 serial, const SearchExclusionPolicy& policy,
                    const std::shared_ptr<std::atomic_bool>& cancel, const QString& cachePath);
  void runScan(const QString& root, quint64 serial, bool includeHidden, const std::shared_ptr<std::atomic_bool>& cancel,
               const SearchExclusionPolicy& policy, bool persistent, bool load, const QString& cachePath);
  void rank();
  void publishScanBatch(const QString& root, quint64 serial, bool includeHidden,
                        const std::shared_ptr<HolonightSearch::Index>& index);
  void finishScan(const QString& root, quint64 serial, bool includeHidden,
                  const std::shared_ptr<HolonightSearch::Index>& index, bool available);
  static QVector<Row> rowsForHits(const QVector<HolonightSearch::Result>& hits, const QString& root,
                                  bool directoriesOnly, const QSet<QByteArray>& missing, int limit);
  void replaceRows(QVector<Row> rows);
  QString root_path_;
  QString query_;
  QString published_query_;
  std::function<HolonightSearch::Boosts(const QString&)> boost_provider_;
  QString error_;
  QString config_error_;
  SearchExclusionPolicy policy_;
  bool policy_loaded_ = false;
  bool directories_only_ = false;
  bool include_hidden_ = false;
  bool scanning_ = false;
  int indexed_count_ = 0;
  quint64 scan_serial_ = 0;
  quint64 rank_serial_ = 0;
  std::shared_ptr<std::atomic_bool> scan_cancel_;
  std::shared_ptr<std::atomic_bool> rank_cancel_;
  QHash<QString, CachedIndex> cache_;
  QList<QString> recency_;
  QVector<Row> rows_;
  bool check_root_ = false;
  quint64 selection_serial_ = 0;
  bool active_ = false;
  bool warming_ = false;
  bool warmed_ = false;
  bool shutting_down_ = false;
  bool job_running_ = false;
  QString job_root_;
  bool job_hidden_ = false;
  int refresh_interval_ = 300000;
  std::function<qint64()> clock_;
  QThreadPool pool_;
  QThreadPool rank_pool_;
  QTimer refresh_timer_;
  QTimer invalidation_timer_;
  QTimer shutdown_timer_;
  QTimer rank_timer_;
  PathScanFunction scanner_;
  QString cache_path_;
  int result_limit_ = 80;
  std::function<SearchConfiguration()> configuration_loader_;
};
