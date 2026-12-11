// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include "cores/pipelined/arbitrator/base.h"

#include <liblv/binding.h>

namespace simtix {
namespace pipelined {

LV_BINDING(simtix, ArbitratorIntf)
    .method("stats", &ArbitratorIntf::stats,
            lv::doc("Statistics group, or nil without statistics"));

}
}  // namespace simtix
