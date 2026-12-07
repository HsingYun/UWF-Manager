// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "domain/uwf/contracts/Backend.h"

namespace uwf::compat {
// Tries primary backends in constructor order, then backends with
// prefersFallback(request) == true; only operations with no effects may retry.
class FallbackUwf final : public UwfTransport {
 public:
  explicit FallbackUwf(std::vector<std::shared_ptr<Backend>> backends);

 protected:
  void onTransportRejected(const Request& request, const Response& response) const override;

 private:
  FallbackUwf(const FallbackUwf&) = default;
  [[nodiscard]] Capability probeImpl(const Request& request) const override;
  [[nodiscard]] Response dispatch(const Request& request, const Context& context) const override;
  [[nodiscard]] std::unique_ptr<UwfTransport> makeReadView() const override;
  std::vector<std::shared_ptr<const UwfTransport>> m_backends;
  std::vector<std::string> m_backendNames;
  std::uint64_t m_logId;
};
}  // namespace uwf::compat
