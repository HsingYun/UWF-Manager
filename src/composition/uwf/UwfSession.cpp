// SPDX-License-Identifier: GPL-3.0-or-later
#include "composition/uwf/UwfSession.h"

#include <utility>

#if defined(UWF_ENABLE_FAILURE_SOLVER)
#include "domain/uwf/solvers/UwfFailureSolver.h"
#endif

namespace uwf::composition {
std::shared_ptr<compat::Uwf> makeUwfSession(std::shared_ptr<compat::UwfTransport> transport, app::UwfStateRefresh refresh) {
#if defined(UWF_ENABLE_FAILURE_SOLVER)
  constexpr app::UwfFailurePrecheck precheck = &compat::inferUwfRequestFailure;
#else
  constexpr app::UwfFailurePrecheck precheck = nullptr;
#endif
  return std::make_shared<app::PrecheckedUwf>(std::move(transport), precheck, std::move(refresh));
}
}  // namespace uwf::composition
