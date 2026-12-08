#pragma once

#include <QByteArrayView>
#include <QString>

#include <sys/stat.h>

inline bool isSvgThumbnail(const QByteArray& path) {
  return path.size() >= 4 && QByteArrayView(path).last(4).compare(".svg", Qt::CaseInsensitive) == 0;
}

inline QString svgThumbnailRevision(const struct stat& metadata) {
  return QStringLiteral("svg-grid-v1:%1:%2:%3:%4:%5:%6:%7")
      .arg(metadata.st_dev)
      .arg(metadata.st_ino)
      .arg(metadata.st_size)
      .arg(metadata.st_mtim.tv_sec)
      .arg(metadata.st_mtim.tv_nsec)
      .arg(metadata.st_ctim.tv_sec)
      .arg(metadata.st_ctim.tv_nsec);
}
