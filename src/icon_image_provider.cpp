#include <QIcon>
#include <QUrlQuery>

#include <HolonightFileBrowser/icon_image_provider.h>
#include <HolonightFileBrowser/icon_name_resolver.h>
#include <holonight/icons/hniconengine.h>
namespace {

// Cost is in pixels; 4096 KiB of ARGB covers thousands of 20 px row icons at 1.5x scale plus the
// preview pane's 128 px variants without growing with directory size.
constexpr qsizetype kCacheCostLimit = qsizetype{4096} * 1024 / 4;
constexpr int kDefaultExtent = 20;

QString normalizedChain(const QString& chain) {
  return chain.split(IconNameResolver::kChainSeparator, Qt::SkipEmptyParts).join(IconNameResolver::kChainSeparator);
}
}  // namespace

IconImageProvider::IconImageProvider() : QQuickImageProvider(QQuickImageProvider::Pixmap), cache_(kCacheCostLimit) {}

QPixmap IconImageProvider::requestPixmap(const QString& chain, QSize* size, const QSize& requestedSize) {
  const auto queryStart = chain.indexOf('?');
  const QUrlQuery query(queryStart < 0 ? QString{} : chain.mid(queryStart + 1));
  QStringList context{query.queryItemValue(QStringLiteral("revision")), QIcon::themeName(), QIcon::fallbackThemeName()};
  context.append(QIcon::themeSearchPaths());
  context.append(QStringLiteral("<fallback-paths>"));
  context.append(QIcon::fallbackSearchPaths());
  if (context != appearance_context_) {
    Holonight::HnIconEngine::refreshAppearance();
    cache_.clear();
    appearance_context_ = context;
  }
  const auto candidates = normalizedChain(queryStart < 0 ? chain : chain.left(queryStart));
  // Qt Quick already multiplies HnIcon's logical sourceSize by the window's effective device pixel
  // ratio, and re-requests when that ratio changes (REQ-F-019), so requestedSize is physical pixels.
  const QSize extent =
      requestedSize.isValid() && !requestedSize.isEmpty() ? requestedSize : QSize(kDefaultExtent, kDefaultExtent);
  const int logicalExtent = qMax(0, query.queryItemValue(QStringLiteral("logicalSize")).toInt());
  const auto sizeSuffix = QStringLiteral("@%1x%2/%3").arg(extent.width()).arg(extent.height()).arg(logicalExtent);
  for (const auto& name : candidates.split(IconNameResolver::kChainSeparator, Qt::SkipEmptyParts)) {
    const auto key = name + sizeSuffix;
    QPixmap pixmap;
    if (const auto* cached = cache_.object(key)) {
      pixmap = *cached;
    } else {
      ++theme_lookup_count_for_test_;
      // Use the shared semantic engine even for colorful SVGs. QIcon's generic SVG
      // loader does not resolve HoloNight's accent roles. Retain Qt's unthemed fallback.
      QIcon icon(new Holonight::HnIconEngine(name, logicalExtent));
      if (icon.isNull()) {
        icon = QIcon::fromTheme(name);
      }
      if (!icon.isNull()) {
        // Explicit ratio 1: extent is already physical, and QIcon::pixmap(QSize) would otherwise
        // multiply it by the application-wide ratio a second time.
        pixmap = icon.pixmap(extent, 1.0);
        if (!pixmap.isNull() && pixmap.size() != extent) {
          // Theme lacks a scalable or exact-size variant; never hand QML an undersized pixmap.
          pixmap = pixmap.scaled(extent, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
      }
      // A null pixmap still costs 1, so misses are remembered as well as hits.
      cache_.insert(key, new QPixmap(pixmap), qMax<qsizetype>(1, qsizetype{extent.width()} * extent.height()));
    }
    if (!pixmap.isNull()) {
      if (size != nullptr) {
        *size = pixmap.size();
      }
      return pixmap;
    }
  }
  return {};
}
