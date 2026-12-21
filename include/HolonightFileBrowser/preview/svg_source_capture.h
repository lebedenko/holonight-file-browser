// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <holonight_images/isolated.h>

namespace HolonightFileBrowser {
struct CapturedSvg {
  QByteArray bytes;
  HolonightImages::SvgResources resources;
};
using SvgSourcePtr = std::shared_ptr<const CapturedSvg>;

struct SvgAcquisition {
  HolonightImages::Outcome outcome;
  HolonightImages::SvgResourceReason reason = HolonightImages::SvgResourceReason::None;
  SvgSourcePtr source{};
};

// Synchronous, worker-owned. A successful capture pins the parent and main file.
// Revalidation detects observed changes, but cannot guarantee an atomic snapshot.
class SvgSourceCapture {
 public:
  SvgSourceCapture();
  ~SvgSourceCapture();
  SvgSourceCapture(SvgSourceCapture&&) noexcept;
  SvgSourceCapture& operator=(SvgSourceCapture&&) noexcept;
  SvgSourceCapture(const SvgSourceCapture&) = delete;
  SvgSourceCapture& operator=(const SvgSourceCapture&) = delete;

  [[nodiscard]] HolonightImages::Outcome capture(const QByteArray& absolutePath, const std::atomic_bool& cancelled);
  [[nodiscard]] QByteArray bytes() const;
  [[nodiscard]] HolonightImages::IsolatedResult<SvgAcquisition> acquire(const HolonightImages::IsolatedClient& client,
                                                                        const std::atomic_bool& cancelled) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace HolonightFileBrowser
