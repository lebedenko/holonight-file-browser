// SPDX-License-Identifier: GPL-3.0-or-later
#include "svg_source_capture_p.h"

#include <QBuffer>
#include <QScopeGuard>
#include <QSet>

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace HolonightFileBrowser {
using namespace HolonightImages;
namespace {
bool validPath(const QString& path) {
  if (path.isEmpty() || path.toUtf8().size() > 1024 || path != path.trimmed() ||
      QString::fromUtf8(path.toUtf8()) != path)
    return false;
  for (const auto c : path) {
    if (c.unicode() < 32 || c.unicode() == 127 || QStringLiteral("%\\?#:").contains(c)) return false;
  }
  for (const auto& part : path.split('/')) {
    if (part.isEmpty() || part == "." || part == "..") return false;
  }
  return true;
}
int openBeneath(int base, const QByteArray& encoded) {
  const open_how how{.flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY,
                     .mode = 0,
                     .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV};
  // ENOSYS/EINVAL are explicit failure, never a pathname fallback.
  return int(syscall(SYS_openat2, base, encoded.constData(), &how, sizeof how));
}
bool regular(int fd, struct stat& record) { return fstat(fd, &record) == 0 && S_ISREG(record.st_mode); }
bool same(const struct stat& a, const struct stat& b) {
  return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_mode == b.st_mode && a.st_size == b.st_size &&
         a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
         a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}
bool revalidate(int base, const QByteArray& path, const struct stat& expected) {
  const int fd = openBeneath(base, path);
  if (fd < 0) return false;
  struct stat actual{};
  const bool matches = regular(fd, actual) && same(expected, actual);
  close(fd);
  return matches;
}
Outcome readFile(int fd, qint64 limit, const std::atomic_bool& cancelled, struct stat& identity, QByteArray& bytes) {
  if (!regular(fd, identity)) return Outcome::IoFailure;
  if (identity.st_size > limit) return Outcome::ResourceLimit;
  char block[65536];
  for (;;) {
    if (cancelled.load()) return Outcome::Cancelled;
    const auto n = read(fd, block, std::min<qint64>(sizeof block, limit - bytes.size() + 1));
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) return Outcome::IoFailure;
    if (!n) break;
    if (bytes.size() + n > limit) return Outcome::ResourceLimit;
    bytes.append(block, n);
  }
  struct stat after{};
  if (bytes.size() != identity.st_size || !regular(fd, after) || !same(identity, after)) return Outcome::IoFailure;
  return cancelled.load() ? Outcome::Cancelled : Outcome::Success;
}

}  // namespace

bool SvgAcquisitionDetail::validNames(const QStringList& names, const QByteArray& mainName) {
  if (names.isEmpty() || names.size() > 256) return false;
  QSet<QByteArray> unique{mainName};
  for (const auto& name : names) {
    if (!validPath(name) || unique.contains(name.toUtf8())) return false;
    unique.insert(name.toUtf8());
  }
  for (const auto& name : unique) {
    for (auto i = name.indexOf('/'); i >= 0; i = name.indexOf('/', i + 1))
      if (unique.contains(name.left(i))) return false;
  }
  return true;
}

struct SvgSourceCapture::State {
  int base = -1;
  int main = -1;
  QByteArray name;
  QByteArray bytes;
  struct stat identity{};
  ~State() {
    if (main >= 0) close(main);
    if (base >= 0) close(base);
  }
};

SvgSourceCapture::SvgSourceCapture() = default;
SvgSourceCapture::~SvgSourceCapture() = default;
SvgSourceCapture::SvgSourceCapture(SvgSourceCapture&&) noexcept = default;
SvgSourceCapture& SvgSourceCapture::operator=(SvgSourceCapture&&) noexcept = default;

Outcome SvgSourceCapture::capture(const QByteArray& path, const std::atomic_bool& cancelled) {
  state_.reset();
  if (cancelled.load()) return Outcome::Cancelled;
  if (!path.startsWith('/') || path.contains('\0')) return Outcome::IoFailure;
  auto state = std::make_unique<State>();
  const auto split = path.lastIndexOf('/') + 1;
  state->name = path.mid(split);
  state->base = open(path.left(split).constData(), O_PATH | O_DIRECTORY | O_CLOEXEC);
  if (state->base < 0) return Outcome::IoFailure;
  // Ordinary SVGs can still be opened through symlinks. Linked acquisition
  // must independently resolve this same inode under containment first.
  state->main = openat(state->base, state->name.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
  if (state->main < 0) return Outcome::IoFailure;
  auto outcome = readFile(state->main, 10 * 1024 * 1024, cancelled, state->identity, state->bytes);
  if (outcome == Outcome::Success) state_ = std::move(state);
  return outcome;
}

QByteArray SvgSourceCapture::bytes() const { return state_ ? state_->bytes : QByteArray{}; }

IsolatedResult<SvgAcquisition> SvgSourceCapture::acquire(const IsolatedClient& client,
                                                         const std::atomic_bool& cancelled) const {
  IsolatedResult<SvgAcquisition> reply;
  reply.runtime = RuntimeStatus::Success;
  auto fail = [&](Outcome outcome, SvgResourceReason reason = SvgResourceReason::None) {
    reply.result = SvgAcquisition{outcome, reason};
    return reply;
  };
  if (cancelled.load()) return fail(Outcome::Cancelled);
  if (!state_ || !revalidate(state_->base, state_->name, state_->identity)) return fail(Outcome::IoFailure);
  QBuffer buffer;
  buffer.setData(state_->bytes);
  buffer.open(QIODevice::ReadOnly);
  auto discovery = client.discoverSvgResources(buffer, cancelled);
  reply.runtime = discovery.runtime;
  reply.diagnostic = discovery.diagnostic;
  if (reply.runtime != RuntimeStatus::Success) return reply;
  const auto& manifest = *discovery.result;
  if (manifest.outcome != Outcome::Success) return fail(manifest.outcome, manifest.resourceReason);
  reply.result = SvgAcquisitionDetail::readResources(state_->base, state_->name, state_->identity, state_->bytes,
                                                     manifest.names, cancelled);
  return reply;
}

SvgAcquisition SvgAcquisitionDetail::readResources(int base, const QByteArray& mainName, const struct stat& identity,
                                                   const QByteArray& mainBytes, const QStringList& names,
                                                   const std::atomic_bool& cancelled,
                                                   const std::function<void()>& beforeRevalidation) {
  if (!validNames(names, mainName)) return {Outcome::Unsupported};
  SvgResources pending;
  QMap<QByteArray, struct stat> records;
  qint64 remaining = 256LL * 1024 * 1024 - mainBytes.size();
  for (const auto& name : names) {
    if (cancelled.load()) return {Outcome::Cancelled};
    const auto path = name.toUtf8();
    const int fd = openBeneath(base, path);
    if (fd < 0) return {Outcome::IoFailure};
    const auto closer = qScopeGuard([fd] { close(fd); });
    auto& bytes = pending[name];
    const auto outcome = readFile(fd, remaining, cancelled, records[path], bytes);
    if (outcome != Outcome::Success) return {outcome};
    remaining -= bytes.size();
  }
  if (beforeRevalidation) beforeRevalidation();
  for (auto it = records.cbegin(); it != records.cend(); ++it) {
    if (cancelled.load()) return {Outcome::Cancelled};
    if (!revalidate(base, it.key(), it.value())) return {Outcome::IoFailure};
  }
  if (!revalidate(base, mainName, identity)) return {Outcome::IoFailure};
  if (cancelled.load()) return {Outcome::Cancelled};
  return {Outcome::Success, SvgResourceReason::None,
          std::make_shared<const CapturedSvg>(mainBytes, std::move(pending))};
}
}  // namespace HolonightFileBrowser
