// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/preview/svg_source_capture_p.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <array>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
using namespace HolonightFileBrowser;
using namespace HolonightImages;
using namespace SvgAcquisitionDetail;

TEST(SvgCapture, IndependentManifestValidation) {
  for (const auto& name : {
           "",
           "/a",
           ".",
           "..",
           "a//b",
           "a/../b",
           "a%2fb",
           "a:b",
           "a#b",
           "a?b",
           "a\\b",
           "a\nb",
           "a ",
           "doc.svg",
           "doc.svg/a",
       }) {
    EXPECT_FALSE(validNames({name}, "doc.svg")) << name;
  }
  EXPECT_FALSE(validNames({"a", "a"}, "doc.svg"));
  EXPECT_FALSE(validNames({"a/b/c", "a"}, "doc.svg"));
  QStringList names;
  for (int index = 0; index < 255; ++index) {
    names.append(QString::number(index));
  }
  names.append(QString(512, QChar(0xe9)));
  EXPECT_TRUE(validNames(names, "doc.svg"));
  names.last().append('x');
  EXPECT_FALSE(validNames(names, "doc.svg"));
  names.last().chop(1);
  names.append("extra");
  EXPECT_FALSE(validNames(names, "doc.svg"));
}

struct SvgFixtureData {
  QTemporaryDir dir;
  const QByteArray path = QFile::encodeName(dir.filePath("doc.svg"));
  int base = -1;
  struct stat identity{};
  std::atomic_bool cancel{false};
  QByteArray xml = "<svg width='12' height='6'><image href='sub/é.png'/><image href='sub/é.png'/></svg>";
};

class SvgFiles : public testing::Test, protected SvgFixtureData {
 protected:
  void writeFile(const QString& name, const QByteArray& bytes) {
    QFile file(dir.filePath(name));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(file.write(bytes), bytes.size());
  }
  void SetUp() override {
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(QDir(dir.path()).mkdir("sub"));
    writeFile("doc.svg", xml);
    writeFile("sub/é.png", "bytes");
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) POSIX open.
    base = open(QFile::encodeName(dir.path()).constData(), O_DIRECTORY | O_CLOEXEC);
    ASSERT_GE(base, 0);
    ASSERT_EQ(stat(path.constData(), &identity), 0);
  }
  void TearDown() override {
    if (base >= 0) {
      close(base);
    }
  }
  SvgAcquisition acquire(const std::function<void()>& barrier = {}) {
    return readResources(base, "doc.svg", identity, xml, {"sub/é.png"}, cancel, barrier);
  }
};

TEST_F(SvgFiles, MainLimitCancellationAndSpecialFiles) {
  SvgSourceCapture capture;
  EXPECT_EQ(capture.capture("doc.svg", cancel), Outcome::IoFailure);
  ASSERT_TRUE(QFile::resize(QFile::decodeName(path), 10 * 1024 * 1024));
  EXPECT_EQ(capture.capture(path, cancel), Outcome::Success);
  EXPECT_EQ(capture.bytes().size(), 10 * 1024 * 1024);
  ASSERT_TRUE(QFile::resize(QFile::decodeName(path), (10 * 1024 * 1024) + 1));
  EXPECT_EQ(capture.capture(path, cancel), Outcome::ResourceLimit);
  EXPECT_TRUE(capture.bytes().isEmpty());
  EXPECT_EQ(capture.capture(path, true), Outcome::Cancelled);
  ASSERT_EQ(mkfifoat(base, "fifo", 0600), 0);
  ASSERT_EQ(symlinkat("sub/é.png", base, "link"), 0);
  ASSERT_EQ(symlinkat("sub", base, "parent"), 0);
  for (const auto& name : {"fifo", "link", "parent/é.png", "sub", "absent"}) {
    EXPECT_EQ(readResources(base, "doc.svg", identity, xml, {name}, cancel).outcome, Outcome::IoFailure);
  }
}

TEST_F(SvgFiles, CombinedLimit) {
  const auto file = dir.filePath("sub/é.png");
  const auto remaining = (256LL * 1024 * 1024) - xml.size();
  ASSERT_TRUE(QFile::resize(file, remaining));
  EXPECT_EQ(acquire().outcome, Outcome::Success);
  ASSERT_TRUE(QFile::resize(file, remaining + 1));
  EXPECT_EQ(acquire().outcome, Outcome::ResourceLimit);
}

TEST_F(SvgFiles, RevalidationRejectsObservedChanges) {
  ASSERT_EQ(acquire().outcome, Outcome::Success);
  EXPECT_EQ(acquire([&] { cancel.store(true); }).outcome, Outcome::Cancelled);
  cancel.store(false);
  EXPECT_FALSE(acquire([&] { writeFile("sub/é.png", "other bytes"); }).source);
  EXPECT_FALSE(acquire([&] {
                 ASSERT_EQ(renameat(base, "sub/é.png", base, "old"), 0);
                 writeFile("sub/é.png", "other bytes");
               }).source);
  EXPECT_FALSE(acquire([&] { writeFile("doc.svg", xml + " "); }).source);
}

TEST_F(SvgFiles, MountCrossingAndUnavailableSyscallFailClosed) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) POSIX open.
  const int root = open("/", O_DIRECTORY | O_CLOEXEC);
  ASSERT_GE(root, 0);
  struct stat main{};
  ASSERT_EQ(fstatat(root, "etc/os-release", &main, 0), 0);
  EXPECT_EQ(readResources(root, "etc/os-release", main, {}, {"proc/version"}, cancel).outcome, Outcome::IoFailure);
  EXPECT_EQ(errno, EXDEV);
  close(root);
  ASSERT_EQ(acquire().outcome, Outcome::Success);
  ASSERT_EXIT(([&] {
                std::array<sock_filter, 4> filter{{
                    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
                    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_openat2, 0, 1),
                    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
                    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
                }};
                sock_fprog prog{.len = filter.size(), .filter = filter.data()};
                // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) Linux prctl.
                if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog)) {
                  _exit(2);
                }
                _exit(acquire().outcome == Outcome::IoFailure ? 0 : 1);
              }()),
              testing::ExitedWithCode(0), "");
}

TEST_F(SvgFiles, MovedCapturePinsDirectoryAcrossRename) {
  if (QString::fromUtf8(BROWSER_TEST_RUNTIME).isEmpty()) {
    GTEST_SKIP();
  }
  SvgSourceCapture original;
  ASSERT_EQ(original.capture(path, cancel), Outcome::Success);
  auto moved = std::move(original);
  // The moved-from capture must expose no bytes after transferring its unique state.
  // NOLINTNEXTLINE(clang-analyzer-cplusplus.Move)
  EXPECT_TRUE(original.bytes().isEmpty());
  QTemporaryDir target;
  ASSERT_TRUE(target.isValid());
  ASSERT_TRUE(QDir().rename(dir.path(), target.filePath("moved")));
  IsolatedClient client(QString::fromUtf8(BROWSER_TEST_RUNTIME));
  const auto result = moved.acquire(client, cancel);
  ASSERT_EQ(result.runtime, RuntimeStatus::Success) << qPrintable(result.diagnostic);
  ASSERT_TRUE(result.result->source);
  EXPECT_EQ(result.result->source->bytes, xml);
  EXPECT_EQ(result.result->source->resources, SvgResources({{"sub/é.png", "bytes"}}));
}
}  // namespace
