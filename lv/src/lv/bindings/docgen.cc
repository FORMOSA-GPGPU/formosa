// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <liblv/binding.h>

LV_SCOPE(lv)
    .function(
        "generate_luals",
        [] {
          return lv::docgen::GenerateLuaLS();
        },
        lv::doc("Generate LuaLS annotations for all loaded bindings."))
    .function(
        "generate_luals",
        [](const std::string &scope) {
          return lv::docgen::GenerateLuaLS(scope);
        },
        lv::params(lv::param("scope")),
        lv::doc("Generate LuaLS annotations for a loaded native scope."));
