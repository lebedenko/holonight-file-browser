// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <HolonightFileBrowser/preview/svg_source_capture.h>
#include <sys/stat.h>

namespace HolonightFileBrowser::SvgAcquisitionDetail {
bool validNames(const QStringList& names, const QByteArray& mainName);
SvgAcquisition readResources(int base, const QByteArray& mainName, const struct stat& identity,
                             const QByteArray& mainBytes, const QStringList& names, const std::atomic_bool& cancelled,
                             const std::function<void()>& beforeRevalidation = {});
}  // namespace HolonightFileBrowser::SvgAcquisitionDetail
