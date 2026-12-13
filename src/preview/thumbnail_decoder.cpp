#include "source_identity.h"
#include "svg_thumbnail_revision.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QSvgRenderer>
#include <QUrl>

#include <HolonightFileBrowser/native_path.h>
#include <HolonightFileBrowser/preview/image_limits.h>
#include <HolonightFileBrowser/preview/svg_helper.h>
#include <HolonightFileBrowser/preview/thumbnail_decoder.h>
#include <HolonightFileBrowser/preview/thumbnail_size.h>
#include <cerrno>
#include <fcntl.h>
#include <holonight_images/image.h>
#include <holonight_images/svg.h>
#include <holonight_thumbnails/isolated.h>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace {
Q_LOGGING_CATEGORY(svgPhases, "holonight.svg.grid.phases", QtWarningMsg)
ThumbnailResult runtimeFailure(HolonightImages::RuntimeStatus status, const QString& diagnostic) {
  ThumbnailResult result;
  result.runtime = status;
  result.diagnostic = diagnostic;
  result.error = HolonightFileBrowser::imageRuntimeError(status);
  return result;
}
ThumbnailResult failure(QString error) { return {.image = {}, .source_size = {}, .error = std::move(error)}; }

QString outcomeError(HolonightImages::Outcome outcome) {
  using HolonightImages::Outcome;
  switch (outcome) {
    case Outcome::Success:
      return {};
    case Outcome::Cancelled:
      return QStringLiteral("Cancelled");
    case Outcome::Unsupported:
      return QStringLiteral("The image format or color profile is not supported.");
    case Outcome::Damaged:
      return QStringLiteral("The image is damaged or could not be decoded.");
    case Outcome::ResourceLimit:
      return QStringLiteral("The image exceeds the viewing limit.");
    case Outcome::IoFailure:
      return QStringLiteral("The image could not be read.");
  }
  Q_UNREACHABLE();
}

ThumbnailResult finish(QImage image, QSize sourceSize) {
  image.convertTo(QImage::Format_ARGB32_Premultiplied);
  if (image.isNull()) {
    return failure(QStringLiteral("There is not enough memory to display this image."));
  }
  image.setDevicePixelRatio(1);
  return {.image = std::move(image), .source_size = sourceSize, .error = {}};
}

HolonightThumbnails::Request cacheRequest(const QByteArray& path, const struct stat& metadata, QSize required,
                                          HolonightThumbnails::Kind kind) {
  const qint64 milliseconds =
      (static_cast<qint64>(metadata.st_mtim.tv_sec) * 1000) + (metadata.st_mtim.tv_nsec / 1000000);
  return {
      .uri = HolonightFileBrowser::localUrl(path),
      .modified = QDateTime::fromMSecsSinceEpoch(milliseconds),
      .size = metadata.st_size,
      .required = required,
      .kind = kind,
      .revision = {},
  };
}

bool sourceMatches(const QByteArray& path, const struct stat& opened) {
  struct stat current{};
  return ::stat(path.constData(), &current) == 0 && current.st_dev == opened.st_dev &&
         current.st_ino == opened.st_ino && current.st_size == opened.st_size &&
         current.st_mtim.tv_sec == opened.st_mtim.tv_sec && current.st_mtim.tv_nsec == opened.st_mtim.tv_nsec;
}

bool useDiskCache(int boxPixels) { return boxPixels > 0 && boxPixels <= 1024; }

bool svgSourceMatches(const QByteArray& path, int descriptor, const QString& revision) {
  struct stat opened{};
  struct stat current{};
  return ::fstat(descriptor, &opened) == 0 && svgThumbnailRevision(opened) == revision &&
         ::stat(path.constData(), &current) == 0 && svgThumbnailRevision(current) == revision;
}

ThumbnailResult decodeLinkedSvg(QFile& file, const QByteArray& path, QSize pixelBox,
                                const std::atomic_bool& cancelled) {
  using namespace HolonightImages;
  const auto source = loadSvg(file, kSvgFileLimitBytes, cancelled);
  if (source.outcome != Outcome::Success) {
    return failure(outcomeError(source.outcome));
  }
  const auto displayPath = QFile::decodeName(path);
  if (QFile::encodeName(displayPath) != path) {
    return failure(outcomeError(Outcome::Unsupported));
  }
  QSvgRenderer renderer;
  const auto inspection = inspectViewerSvg(source.bytes, displayPath, renderer, cancelled);
  if (!renderer.isValid() || cancelled.load()) {
    return failure(outcomeError(cancelled.load() ? Outcome::Cancelled : inspection.outcome));
  }
  const auto size = inspection.facts.documentSize;
  auto result = finish(renderLocalSvg(renderer, size, pixelBox, cancelled),
                       svgPixelSize(size, {kThumbnailBoxLogical, kThumbnailBoxLogical}));
  result.cache_eligible = false;
  return result;
}

class GridRuntimeSelection {
 public:
  explicit GridRuntimeSelection(QString directory)
      : directory_(std::move(directory)),
        selector_(QFile::encodeName(directory_ + "/current")),
        generations_(QFile::encodeName(directory_ + "/generations")) {}

  std::optional<HolonightImages::IsolatedClient> client(QString& diagnostic) {
    const std::scoped_lock lock(mutex_);
    struct stat identity{};
    const bool exists = ::lstat(selector_.constData(), &identity) == 0;
    if (!owner_) {
      struct stat generations{};
      if (!exists && errno == ENOENT && ::lstat(generations_.constData(), &generations) != 0 && errno == ENOENT) {
        return HolonightImages::IsolatedClient(directory_);
      }
      owner_ = std::make_unique<HolonightImages::RuntimeOwner>(directory_);
    } else if (exists != exists_ || (exists && !sameSelector(identity, identity_))) {
      owner_->refresh();
    }
    identity_ = identity;
    exists_ = exists;
    auto generation = owner_->acquire();
    if (!generation) {
      diagnostic = owner_->diagnostic();
      return std::nullopt;
    }
    return HolonightImages::IsolatedClient(std::move(generation));
  }

 private:
  static bool sameSelector(const struct stat& left, const struct stat& right) {
    return left.st_dev == right.st_dev && left.st_ino == right.st_ino && left.st_ctim.tv_sec == right.st_ctim.tv_sec &&
           left.st_ctim.tv_nsec == right.st_ctim.tv_nsec;
  }

  QString directory_;
  QByteArray selector_;
  QByteArray generations_;
  std::mutex mutex_;
  std::unique_ptr<HolonightImages::RuntimeOwner> owner_;
  struct stat identity_{};
  bool exists_ = false;
};

// Keep cache lookup, source checks, decode, and atomic publication in transaction order.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
ThumbnailResult decodeSvg(QFile& file, const QByteArray& path, const struct stat& metadata, int boxPixels,
                          const QString& expectedRevision, const std::atomic_bool& cancelled,
                          const HolonightImages::IsolatedClient& client) {
  using namespace HolonightImages;
  const auto revision = svgThumbnailRevision(metadata);
  const auto sourceUnchanged = [&] { return svgSourceMatches(path, file.handle(), revision); };
  const auto changed = [] { return failure(QStringLiteral("The image changed while it was being read.")); };
  if ((!expectedRevision.isEmpty() && expectedRevision != revision) || !sourceUnchanged()) {
    return changed();
  }
  if (boxPixels <= 0) {
    return failure(outcomeError(Outcome::ResourceLimit));
  }

  const QSize pixelBox(boxPixels, boxPixels);
  const QSize logicalBox(kThumbnailBoxLogical, kThumbnailBoxLogical);
  HolonightThumbnails::Request cache;
  HolonightThumbnails::IsolatedLookup hit;
  auto reply = client.svgSourceTransaction(
      file, kSvgFileLimitBytes, kImageLimitBytes, cancelled,
      [&](const SvgInspection& inspection, const SvgCacheDecoder& decode) -> std::optional<QSize> {
        if (useDiskCache(boxPixels) && sourceUnchanged()) {
          cache = cacheRequest(path, metadata, svgPixelSize(inspection.facts.documentSize, pixelBox),
                               HolonightThumbnails::Kind::Svg);
          cache.revision = revision;
          QElapsedTimer lookup;
          if (svgPhases().isDebugEnabled()) {
            lookup.start();
          }
          if (decode) {
            hit.image = HolonightThumbnails::lookupIsolated(cache, decode, cancelled);
          } else {
            hit = HolonightThumbnails::lookupIsolated(cache, client, cancelled);
          }
          qCDebug(svgPhases) << "disk-lookup-inclusive-ns" << lookup.nsecsElapsed();
          if (hit.image || hit.runtime != RuntimeStatus::Success) {
            return std::nullopt;
          }
        }
        return sourceUnchanged() ? std::optional{pixelBox} : std::nullopt;
      });
  if (reply.runtime != RuntimeStatus::Success) {
    return runtimeFailure(reply.runtime, reply.diagnostic);
  }
  if (hit.runtime != RuntimeStatus::Success) {
    return runtimeFailure(hit.runtime, hit.diagnostic);
  }
  if (cancelled.load()) {
    return runtimeFailure(RuntimeStatus::Cancelled, {});
  }
  if (!sourceUnchanged()) {
    return changed();
  }
  auto& rendered = *reply.result;
  const auto& inspection = rendered.inspection;
  if (inspection.outcome == Outcome::Unsupported &&
      inspection.resourceReason == SvgResourceReason::LocalImageReference) {
    auto result = decodeLinkedSvg(file, path, pixelBox, cancelled);
    return sourceUnchanged() ? result : changed();
  }
  if (inspection.outcome != Outcome::Success) {
    return failure(outcomeError(inspection.outcome));
  }
  const auto sourceSize = svgPixelSize(inspection.facts.documentSize, logicalBox);
  if (hit.image) {
    return finish(std::move(*hit.image), sourceSize);
  }
  auto result = finish(std::move(rendered.image), sourceSize);
  if (!result.image.isNull() && useDiskCache(boxPixels) && !cancelled.load()) {
    // A retarget during PNG encoding must abort the atomic cache write as well.
    std::atomic_bool abortStore{false};
    HolonightThumbnails::store(cache, result.image, abortStore, [&](HolonightThumbnails::Stage) {
      abortStore = cancelled.load() || !sourceUnchanged();
    });
  }
  return sourceUnchanged() ? result : changed();
}

ThumbnailResult decodeRaster(QFile& file, const QByteArray& path, const struct stat& metadata, int boxPixels,
                             const std::atomic_bool& cancelled, const QString& runtimeDirectory) {
  const HolonightImages::IsolatedClient client(runtimeDirectory);
  const auto inspected =
      client.inspect(file, kRasterLimits, cancelled, HolonightImages::OrientationPolicy::Apply, false);
  if (inspected.runtime != HolonightImages::RuntimeStatus::Success) {
    return runtimeFailure(inspected.runtime, inspected.diagnostic);
  }
  const auto& inspection = *inspected.result;
  if (inspection.outcome != HolonightImages::Outcome::Success) {
    return failure(outcomeError(inspection.outcome));
  }
  const QSize pixelBox(boxPixels, boxPixels);
  const auto required = inspection.orientedSize.width() <= boxPixels && inspection.orientedSize.height() <= boxPixels
                            ? inspection.orientedSize
                            : inspection.orientedSize.scaled(pixelBox, Qt::KeepAspectRatio);
  auto cache = cacheRequest(path, metadata, required, HolonightThumbnails::Kind::Raster);
  if (isAvifOrHeif(inspection.format)) {
    cache.kind = HolonightThumbnails::Kind::ValidatedRaster;
    cache.revision = sourceIdentity(metadata);
  }
  if (useDiskCache(boxPixels)) {
    auto hit = HolonightThumbnails::lookupIsolated(cache, client, cancelled);
    if (hit.runtime != HolonightImages::RuntimeStatus::Success) {
      return runtimeFailure(hit.runtime, hit.diagnostic);
    }
    if (hit.image) {
      return finish(std::move(*hit.image), inspection.orientedSize);
    }
  }
  auto reply = client.decode(file, {.limits = kRasterLimits, .bound = {boxPixels, boxPixels}}, cancelled);
  if (reply.runtime != HolonightImages::RuntimeStatus::Success) {
    return runtimeFailure(reply.runtime, reply.diagnostic);
  }
  auto& decoded = *reply.result;
  if (decoded.outcome != HolonightImages::Outcome::Success || decoded.image.isNull()) {
    return failure(outcomeError(decoded.outcome));
  }
  auto result = finish(std::move(decoded.image), decoded.inspection.orientedSize);
  if (!result.image.isNull() && useDiskCache(boxPixels) && !cancelled.load() && sourceMatches(path, metadata)) {
    HolonightThumbnails::store(cache, result.image, cancelled);
  }
  return result;
}
}  // namespace

ThumbnailResult decodeThumbnail(const ThumbnailRequest& request, const std::atomic_bool& cancelled) {
  return decodeThumbnail(request, cancelled, HolonightFileBrowser::defaultImageRuntimeOptions());
}
namespace {
ThumbnailResult decodeThumbnailWithRuntime(const ThumbnailRequest& request, const std::atomic_bool& cancelled,
                                           const HolonightFileBrowser::ImageRuntimeOptions& options,
                                           GridRuntimeSelection* svgRuntime) {
  if (cancelled.load()) {
    return failure(outcomeError(HolonightImages::Outcome::Cancelled));
  }
  const auto path = request.native_path.isEmpty() ? QFile::encodeName(QFileInfo(request.path).absoluteFilePath())
                                                  : request.native_path;
  if (!HolonightFileBrowser::absoluteNativePath(path)) {
    return failure(QStringLiteral("Invalid image path."));
  }
  // POSIX open has a variadic signature even when no creation mode is needed.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  const int descriptor = ::open(path.constData(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
  if (descriptor < 0) {
    return failure(QStringLiteral("The file could not be opened for reading."));
  }
  QFile file;
  if (!file.open(descriptor, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
    ::close(descriptor);
    return failure(QStringLiteral("The file could not be opened for reading."));
  }
  struct stat metadata{};
  if (::fstat(descriptor, &metadata) != 0 || !S_ISREG(metadata.st_mode)) {
    return failure(QStringLiteral("Not a regular image file."));
  }
  if (isSvgThumbnail(path)) {
    QElapsedTimer selection;
    if (svgPhases().isDebugEnabled()) {
      selection.start();
    }
    QString diagnostic;
    const auto client = svgRuntime != nullptr ? svgRuntime->client(diagnostic)
                                              : std::optional{HolonightImages::IsolatedClient(options.directory)};
    qCDebug(svgPhases) << "grid-runtime-selection-ns" << selection.nsecsElapsed();
    if (!client) {
      return runtimeFailure(HolonightImages::RuntimeStatus::Unavailable, diagnostic);
    }
    return decodeSvg(file, path, metadata, request.box_pixels, request.svg_revision, cancelled, *client);
  }
  return decodeRaster(file, path, metadata, request.box_pixels, cancelled, options.directory);
}

}  // namespace

ThumbnailResult decodeThumbnail(const ThumbnailRequest& request, const std::atomic_bool& cancelled,
                                const HolonightFileBrowser::ImageRuntimeOptions& options) {
  return decodeThumbnailWithRuntime(request, cancelled, options, nullptr);
}

std::function<ThumbnailResult(const ThumbnailRequest&, const std::atomic_bool&)> makeGridThumbnailDecoder(
    HolonightFileBrowser::ImageRuntimeOptions options) {
  auto svgRuntime = std::make_shared<GridRuntimeSelection>(options.directory);
  return [options = std::move(options), svgRuntime = std::move(svgRuntime)](const ThumbnailRequest& request,
                                                                            const std::atomic_bool& cancelled) {
    return decodeThumbnailWithRuntime(request, cancelled, options, svgRuntime.get());
  };
}
