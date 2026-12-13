#pragma once

#include <QByteArrayView>
#include <QString>

#include <sys/stat.h>

inline QString sourceIdentity(const struct stat& info) {
  return QStringLiteral("%1:%2:%3:%4:%5:%6:%7")
      .arg(info.st_dev)
      .arg(info.st_ino)
      .arg(info.st_size)
      .arg(info.st_mtim.tv_sec)
      .arg(info.st_mtim.tv_nsec)
      .arg(info.st_ctim.tv_sec)
      .arg(info.st_ctim.tv_nsec);
}

inline bool isAvifOrHeif(QByteArrayView format) {
  return format == "avif" || format == "heif";
}
