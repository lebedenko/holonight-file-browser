// SPDX-License-Identifier: GPL-3.0-or-later
#include "svg_source_capture_p.h"

#include <QBuffer>
#include <QScopeGuard>
#include <QSet>

#include <algorithm>
#include <array>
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
      QString::fromUtf8(path.toUtf8()) != path) {
    return false;
  }
  for (const auto character : path) {
    if (character.unicode() < 32 || character.unicode() == 127 || QStringLiteral("%\\?#:").contains(character)) {
      return false;
    }
  }
  return std::ranges::all_of(path.split('/'),
                             [](const QString& part) { return !part.isEmpty() && part != "." && part != ".."; });
}
int openBeneath(int base, const QByteArray& encoded) {
  const open_how how{
      .flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY,
      .mode = 0,
      .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV,
  };
  // ENOSYS/EINVAL are explicit failure, never a pathname fallback.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) Linux system interface.
  return static_cast<int>(syscall(SYS_openat2, base, encoded.constData(), &how, sizeof how));
}
bool regular(int descriptor, struct stat& record) { return fstat(descriptor, &record) == 0 && S_ISREG(record.st_mode); }
bool same(const struct stat& first, const struct stat& second) {
  return first.st_dev == second.st_dev && first.st_ino == second.st_ino && first.st_mode == second.st_mode &&
         first.st_size == second.st_size && first.st_mtim.tv_sec == second.st_mtim.tv_sec &&
         first.st_mtim.tv_nsec == second.st_mtim.tv_nsec && first.st_ctim.tv_sec == second.st_ctim.tv_sec &&
         first.st_ctim.tv_nsec == second.st_ctim.tv_nsec;
}
bool revalidate(int base, const QByteArray& path, const struct stat& expected) {
  const int descriptor = openBeneath(base, path);
  if (descriptor < 0) {
    return false;
  }
  struct stat actual{};
  const bool matches = regular(descriptor, actual) && same(expected, actual);
  close(descriptor);
  return matches;
}
Outcome readFile(int descriptor, qint64 limit, const std::atomic_bool& cancelled, struct stat& identity,
                 QByteArray& bytes) {
  if (!regular(descriptor, identity)) {
    return Outcome::IoFailure;
  }
  if (identity.st_size > limit) {
    return Outcome::ResourceLimit;
  }
  std::array<char, 65536> block{};
  for (;;) {
    if (cancelled.load()) {
      return Outcome::Cancelled;
    }
    const auto count = read(descriptor, block.data(), std::min<qint64>(block.size(), limit - bytes.size() + 1));
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count < 0) {
      return Outcome::IoFailure;
    }
    if (count == 0) {
      break;
    }
    if (bytes.size() + count > limit) {
      return Outcome::ResourceLimit;
    }
    bytes.append(block.data(), count);
  }
  struct stat after{};
  if (bytes.size() != identity.st_size || !regular(descriptor, after) || !same(identity, after)) {
    return Outcome::IoFailure;
  }
  return cancelled.load() ? Outcome::Cancelled : Outcome::Success;
}

}  // namespace

bool SvgAcquisitionDetail::validNames(const QStringList& names, const QByteArray& mainName) {
  if (names.isEmpty() || names.size() > 256) {
    return false;
  }
  QSet<QByteArray> unique{mainName};
  for (const auto& name : names) {
    if (!validPath(name) || unique.contains(name.toUtf8())) {
      return false;
    }
    unique.insert(name.toUtf8());
  }
  for (const auto& name : unique) {
    for (auto i = name.indexOf('/'); i >= 0; i = name.indexOf('/', i + 1)) {
      if (unique.contains(name.left(i))) {
        return false;
      }
    }
  }
  return true;
}

struct SvgSourceCapture::State {
  int base = -1;
  int main = -1;
  QByteArray name;
  QByteArray bytes;
  struct stat identity{};
  State() = default;
  State(const State&) = delete;
  State& operator=(const State&) = delete;
  State(State&&) = delete;
  State& operator=(State&&) = delete;
  ~State() {
    if (main >= 0) {
      close(main);
    }
    if (base >= 0) {
      close(base);
    }
  }
};

SvgSourceCapture::SvgSourceCapture() = default;
SvgSourceCapture::~SvgSourceCapture() = default;
SvgSourceCapture::SvgSourceCapture(SvgSourceCapture&&) noexcept = default;
SvgSourceCapture& SvgSourceCapture::operator=(SvgSourceCapture&&) noexcept = default;

Outcome SvgSourceCapture::capture(const QByteArray& path, const std::atomic_bool& cancelled) {
  state_.reset();
  if (cancelled.load()) {
    return Outcome::Cancelled;
  }
  if (!path.startsWith('/') || path.contains('\0')) {
    return Outcome::IoFailure;
  }
  auto state = std::make_unique<State>();
  const auto split = path.lastIndexOf('/') + 1;
  state->name = path.mid(split);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) Linux system interface.
  state->base = open(path.left(split).constData(), O_PATH | O_DIRECTORY | O_CLOEXEC);
  if (state->base < 0) {
    return Outcome::IoFailure;
  }
  // Ordinary SVGs can still be opened through symlinks. Linked acquisition
  // must independently resolve this same inode under containment first.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) Linux system interface.
  state->main = openat(state->base, state->name.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
  if (state->main < 0) {
    return Outcome::IoFailure;
  }
  auto outcome = readFile(state->main, 10 * 1024 * 1024, cancelled, state->identity, state->bytes);
  if (outcome == Outcome::Success) {
    state_ = std::move(state);
  }
  return outcome;
}

QByteArray SvgSourceCapture::bytes() const { return state_ ? state_->bytes : QByteArray{}; }

IsolatedResult<SvgAcquisition> SvgSourceCapture::acquire(const IsolatedClient& client,
                                                         const std::atomic_bool& cancelled) const {
  IsolatedResult<SvgAcquisition> reply;
  reply.runtime = RuntimeStatus::Success;
  auto fail = [&](Outcome outcome, SvgResourceReason reason = SvgResourceReason::None) {
    reply.result = SvgAcquisition{.outcome = outcome, .reason = reason};
    return reply;
  };
  if (cancelled.load()) {
    return fail(Outcome::Cancelled);
  }
  if (!state_ || !revalidate(state_->base, state_->name, state_->identity)) {
    return fail(Outcome::IoFailure);
  }
  QBuffer buffer;
  buffer.setData(state_->bytes);
  buffer.open(QIODevice::ReadOnly);
  auto discovery = client.discoverSvgResources(buffer, cancelled);
  reply.runtime = discovery.runtime;
  reply.diagnostic = discovery.diagnostic;
  if (reply.runtime != RuntimeStatus::Success) {
    return reply;
  }
  const auto& manifest = *discovery.result;
  if (manifest.outcome != Outcome::Success) {
    return fail(manifest.outcome, manifest.resourceReason);
  }
  reply.result = SvgAcquisitionDetail::readResources(state_->base, state_->name, state_->identity, state_->bytes,
                                                     manifest.names, cancelled);
  return reply;
}

SvgAcquisition SvgAcquisitionDetail::readResources(int base, const QByteArray& mainName, const struct stat& identity,
                                                   const QByteArray& mainBytes, const QStringList& names,
                                                   const std::atomic_bool& cancelled,
                                                   const std::function<void()>& beforeRevalidation) {
  if (!validNames(names, mainName)) {
    return {.outcome = Outcome::Unsupported};
  }
  SvgResources pending;
  QMap<QByteArray, struct stat> records;
  qint64 remaining = (256LL * 1024 * 1024) - mainBytes.size();
  for (const auto& name : names) {
    if (cancelled.load()) {
      return {.outcome = Outcome::Cancelled};
    }
    const auto path = name.toUtf8();
    const int descriptor = openBeneath(base, path);
    if (descriptor < 0) {
      return {.outcome = Outcome::IoFailure};
    }
    const auto closer = qScopeGuard([descriptor] { close(descriptor); });
    auto& bytes = pending[name];
    const auto outcome = readFile(descriptor, remaining, cancelled, records[path], bytes);
    if (outcome != Outcome::Success) {
      return {.outcome = outcome};
    }
    remaining -= bytes.size();
  }
  if (beforeRevalidation) {
    beforeRevalidation();
  }
  for (auto it = records.cbegin(); it != records.cend(); ++it) {
    if (cancelled.load()) {
      return {.outcome = Outcome::Cancelled};
    }
    if (!revalidate(base, it.key(), it.value())) {
      return {.outcome = Outcome::IoFailure};
    }
  }
  if (!revalidate(base, mainName, identity)) {
    return {.outcome = Outcome::IoFailure};
  }
  if (cancelled.load()) {
    return {.outcome = Outcome::Cancelled};
  }
  return {
      .outcome = Outcome::Success,
      .reason = SvgResourceReason::None,
      .source = std::make_shared<const CapturedSvg>(mainBytes, std::move(pending)),
  };
}
}  // namespace HolonightFileBrowser
