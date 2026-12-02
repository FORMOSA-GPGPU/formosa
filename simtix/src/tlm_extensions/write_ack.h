/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <tlm.h>

#include <cstdint>

namespace simtix {

/**
 * @brief Asks a cache for a write ack once its next level performs a write.
 *
 * A cache that answers a write before its next level does, such as a
 * write-through cache with a write buffer, sets `ack_pending` on the response
 * and later puts `tag` to its WriteAckIf channel. A write without this
 * extension, or to a cache without a bound write-ack channel, never has an ack
 * pending.
 */
struct WriteAckExtension : tlm::tlm_extension<WriteAckExtension> {
  uint64_t tag = 0;  ///< Chosen by the initiator; opaque to the cache.
  bool ack_pending = false;

  tlm_extension_base *clone() const override {
    auto *ext = new WriteAckExtension;
    ext->copy_from(*this);
    return ext;
  }

  void copy_from(const tlm_extension_base &other) override {
    const auto &ext = static_cast<const WriteAckExtension &>(other);
    tag = ext.tag;
    ack_pending = ext.ack_pending;
  }
};

/**
 * @brief Channel interface that carries the tag of each pending write ack.
 *
 * A cache puts a tag once its next level performs the write and holds the
 * memory response while the channel is full.
 */
using WriteAckIf = tlm::tlm_fifo_put_if<uint64_t>;

}  // namespace simtix
