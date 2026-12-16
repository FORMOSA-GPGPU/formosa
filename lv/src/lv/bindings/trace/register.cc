// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <liblv/binding.h>

// The implementation in liblv owns private types. Register them only when
// Lua loads this scope, without exposing those types in the public headers.
namespace lv::trace {
void RegisterBindings();
}  // namespace lv::trace

LV_SCOPE(trace).init(lv::trace::RegisterBindings);
