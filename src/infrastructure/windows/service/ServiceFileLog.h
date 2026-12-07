// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

namespace uwf::windows {
class ServiceFileLog final {
 public:
  ServiceFileLog() noexcept;
  ~ServiceFileLog();
  ServiceFileLog(const ServiceFileLog&) = delete;
  ServiceFileLog& operator=(const ServiceFileLog&) = delete;
};
}  // namespace uwf::windows
