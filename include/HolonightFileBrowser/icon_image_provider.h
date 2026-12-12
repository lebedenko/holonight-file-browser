#pragma once

#include <QCache>
#include <QPixmap>
#include <QQuickImageProvider>
#include <QString>
#include <QStringList>

// Serves image://icon/<name1>/<name2>/... (SPEC.md REQ-F-002).
// Optional query parameters: revision=<appearance-revision> invalidates cached theme results,
// and logicalSize=<logical-pixels> selects artwork for that logical extent. Qt Quick supplies
// the physical raster dimensions in requestedSize.
// The chain is produced by IconNameResolver and carried by DirectoryModel::IconNameRole. Candidates
// use the shared semantic engine in order, with Qt's unthemed fallback (REQ-F-001). A total miss
// returns a null pixmap so the consuming HnIcon reports hasError and QML shows the bundled glyph
// (REQ-F-016). Pixmap-type (not Image, not async): Qt Quick only guarantees GUI-thread calls for
// Pixmap providers, which QIconLoader requires (REQ-NF-001) — so no locking is needed here.
class IconImageProvider final : public QQuickImageProvider {
 public:
  IconImageProvider();
  QPixmap requestPixmap(const QString& chain, QSize* size, const QSize& requestedSize) override;

 private:
  friend struct IconImageProviderTestAccess;
  // Keys include the name, physical width and height, and logical extent. Misses are cached too.
  QCache<QString, QPixmap> cache_;
  QStringList appearance_context_;
  int theme_lookup_count_for_test_ = 0;
};
