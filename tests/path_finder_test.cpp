#include <QFile>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <HolonightFileBrowser/search/path_finder_model.h>
#include <gtest/gtest.h>

namespace {
PathCandidate candidate(const QString& root, const QByteArray& name) {
  const auto path = QFile::encodeName(root) + '/' + name;
  return {
      .path = QFile::decodeName(path),
      .relative_path = QFile::decodeName(name),
      .directory = false,
      .native_path = path,
      .native_relative_path = name,
  };
}

bool settled(BrowserPathFinderModel& model, int rows) {
  return QTest::qWaitFor([&] { return !model.scanning() && model.rowCount() == rows; });
}
}  // namespace

TEST(PathFinder, PartialResultsRetryOnlyAfterRefreshInterval) {
  QTemporaryDir dir;
  const auto cache = dir.filePath("snapshot");
  const auto home = BrowserPathFinderModel::homePath();
  std::atomic_int calls = 0;
  qint64 now = 1000;
  BrowserPathFinderModel model([&](const QString& root, bool, const auto&, const auto&, const auto& ready) {
    const bool success = ++calls == 2;
    ready({candidate(root, success ? "file-new" : "file-partial")});
    return success;
  });
  model.setClock([&] { return now; });
  model.setCachePath(cache);
  model.setRefreshInterval(100);
  model.start(home, false);
  model.setQuery("file");
  ASSERT_TRUE(settled(model, 1));
  EXPECT_FALSE(model.error().isEmpty());
  EXPECT_EQ(model.indexedCount(), 1);
  EXPECT_FALSE(QFile::exists(cache));
  now += 99;
  model.setRoot(home);
  model.setQuery("file-partial");
  ASSERT_TRUE(settled(model, 1));
  EXPECT_EQ(calls, 1);
  EXPECT_FALSE(model.error().isEmpty());
  ++now;
  model.setRoot(home);
  model.setQuery("file-new");
  ASSERT_TRUE(settled(model, 1));
  EXPECT_EQ(calls, 2);
  EXPECT_TRUE(model.error().isEmpty());
  EXPECT_TRUE(QFile::exists(cache));
}

TEST(PathFinder, FailedRefreshPreservesCompleteIndexAndSnapshot) {
  QTemporaryDir dir;
  const auto cache = dir.filePath("snapshot");
  const auto home = BrowserPathFinderModel::homePath();
  qint64 now = 1000;
  std::atomic_int calls = 0;
  BrowserPathFinderModel model([&](const QString& root, bool, const auto&, const auto&, const auto& ready) {
    const bool success = ++calls == 1;
    ready({candidate(root, success ? "file-good" : "file-partial")});
    return success;
  });
  model.setCachePath(cache);
  model.setClock([&] { return now; });
  model.setRefreshInterval(1000);
  model.start(home, false);
  model.setQuery("file");
  ASSERT_TRUE(settled(model, 1));
  QFile file(cache);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const auto original = file.readAll();
  ASSERT_FALSE(original.isEmpty());
  file.close();
  now += 1000;
  model.setRoot(home);
  ASSERT_TRUE(settled(model, 1));
  EXPECT_EQ(model.pathAt(0), home + "/file-good");
  EXPECT_FALSE(model.error().isEmpty());
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  EXPECT_EQ(file.readAll(), original);
  BrowserPathFinderModel restored([](const QString& root, bool, const auto&, const auto&, const auto& ready) {
    ready({candidate(root, "file-partial")});
    return false;
  });
  restored.setCachePath(cache);
  restored.start(home, false);
  restored.setQuery("file");
  ASSERT_TRUE(settled(restored, 1));
  EXPECT_EQ(restored.pathAt(0), home + "/file-good");
  EXPECT_FALSE(restored.error().isEmpty());
}

TEST(PathFinder, NativeMissingSuppressesOnlyOneDisplayCollision) {
  QTemporaryDir dir;
  BrowserPathFinderModel model([](const QString& root, bool, const auto&, const auto&, const auto& ready) {
    ready({candidate(root, "file\xfe"), candidate(root, "file\xff"), candidate(root, "file-normal")});
    return true;
  });
  model.start(dir.path(), false);
  model.setQuery("file");
  ASSERT_TRUE(settled(model, 3));
  model.reportMissing(dir.filePath("file-normal"));
  ASSERT_TRUE(settled(model, 2));
  ASSERT_EQ(model.pathAt(0), model.pathAt(1));
  const auto survivor = model.nativePathAt(1);
  ASSERT_NE(model.nativePathAt(0), survivor);
  model.reportMissingNative(model.nativePathAt(0));
  ASSERT_TRUE(settled(model, 1));
  EXPECT_EQ(model.nativePathAt(0), survivor);
}

TEST(PathFinder, SwitchToFreshRootDropsObsoleteForegroundWork) {
  QTemporaryDir dir;
  const auto cachedRoot = dir.filePath("a");
  const auto blockedRoot = dir.filePath("b");
  const auto pendingRoot = dir.filePath("c");
  QSemaphore entered;
  QSemaphore release;
  std::atomic_int calls = 0;
  std::atomic_bool cancelled = false;
  std::atomic_bool warmed = false;
  BrowserPathFinderModel model(
      [&](const QString& root, bool hidden, const auto&, const auto& cancel, const auto& ready) {
        ++calls;
        if (root == BrowserPathFinderModel::homePath()) {
          warmed = true;
        }
        if (root == blockedRoot) {
          entered.release();
          release.tryAcquire(1, 3000);
          cancelled = cancel.load();
        }
        ready({candidate(root, hidden ? "file-hidden" : "file-visible")});
        return true;
      });
  model.start(cachedRoot, false);
  model.setQuery("file");
  ASSERT_TRUE(settled(model, 1));
  model.setRoot(blockedRoot);
  ASSERT_TRUE(entered.tryAcquire(1, 3000));
  model.setRoot(pendingRoot);
  model.setIncludeHidden(true);
  model.setRoot(cachedRoot);
  model.setIncludeHidden(false);
  release.release();
  model.warmUp();
  ASSERT_TRUE(QTest::qWaitFor([&] { return warmed.load(); }));
  ASSERT_TRUE(settled(model, 1));
  EXPECT_TRUE(cancelled);
  EXPECT_EQ(calls, 3);
  EXPECT_EQ(model.pathAt(0), cachedRoot + "/file-visible");
  model.setRoot(pendingRoot);
  model.setIncludeHidden(true);
  ASSERT_TRUE(settled(model, 1));
  EXPECT_EQ(model.pathAt(0), pendingRoot + "/file-hidden");
}

TEST(PathFinder, ShutdownCancelsRunningScanAndRejectsLateBatch) {
  QSemaphore entered;
  std::atomic_bool cancelled = false;
  BrowserPathFinderModel model([&](const QString& root, bool, const auto&, const auto& cancel, const auto& ready) {
    entered.release();
    QDeadlineTimer deadline(3000);
    while (!cancel.load() && !deadline.hasExpired()) {
      QThread::msleep(1);
    }
    cancelled = cancel.load();
    ready({candidate(root, "late")});
    return false;
  });
  QSignalSpy finished(&model, &BrowserPathFinderModel::shutdownFinished);
  model.start("/a", false);
  model.setQuery("late");
  ASSERT_TRUE(entered.tryAcquire(1, 3000));
  model.setRoot("/b");
  model.shutdown();
  ASSERT_TRUE(QTest::qWaitFor([&] { return finished.count() == 1; }));
  EXPECT_TRUE(cancelled);
  EXPECT_EQ(model.indexedCount(), 0);
  EXPECT_FALSE(model.scanning());
  EXPECT_TRUE(model.error().isEmpty());
}

TEST(PathFinder, FourIndexesShareRecencyAcrossHiddenModes) {
  std::atomic_int calls = 0;
  BrowserPathFinderModel model([&](const QString& root, bool hidden, const auto&, const auto&, const auto& ready) {
    ++calls;
    ready({candidate(root, hidden ? "hidden" : "visible")});
    return true;
  });
  model.start("/a", false);
  model.setQuery("visible");
  ASSERT_TRUE(settled(model, 1));
  model.setIncludeHidden(true);
  model.setQuery("hidden");
  ASSERT_TRUE(settled(model, 1));
  for (const auto& root : {"/b", "/c"}) {
    model.setRoot(root);
    ASSERT_TRUE(settled(model, 1));
  }
  model.setRoot("/a");
  ASSERT_TRUE(settled(model, 1));
  EXPECT_EQ(calls, 4);
  model.setRoot("/d");
  ASSERT_TRUE(settled(model, 1));
  model.setRoot("/a");
  ASSERT_TRUE(settled(model, 1));
  EXPECT_EQ(calls, 5);
  model.setIncludeHidden(false);
  model.setQuery("visible");
  ASSERT_TRUE(settled(model, 1));
  EXPECT_EQ(calls, 6);
}
