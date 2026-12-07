// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

namespace uwf::app {
// A child edit contributes only explicitly changed fields. Independent changes
// in the parent survive both rebase and commit.
template <class Draft, auto... Members>
struct ThreeWayDraft {
  struct Result {
    Draft draft;
    bool conflicted = false;
  };
  [[nodiscard]] static Result merge(const Draft& origin, const Draft& local, const Draft& parent) {
    Result result{parent};
    const auto mergeField = [&](auto member) {
      if (local.*member == origin.*member) return;
      if (parent.*member != origin.*member && parent.*member != local.*member) result.conflicted = true;
      result.draft.*member = local.*member;
    };
    (mergeField(Members), ...);
    return result;
  }
  static void rebase(Draft& origin, Draft& local, const Draft& parent, auto onRebase) {
    const auto rebaseField = [&](auto member) {
      if (parent.*member == origin.*member || (local.*member != origin.*member && local.*member != parent.*member)) return;
      local.*member = origin.*member = parent.*member;
      onRebase(member);
    };
    (rebaseField(Members), ...);
  }
};
}  // namespace uwf::app
