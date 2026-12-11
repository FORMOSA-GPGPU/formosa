/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "cores/pipelined/packet.h"
#include "liblv/common/ip_extension.h"
#include "liblv/mm/static.h"

namespace simtix::pipelined {

class FetchEntry;

// Only the original fetch payload carries the frontend's return association.
struct FetchEntryExtension : tlm::tlm_extension<FetchEntryExtension> {
  FetchEntry *entry = nullptr;

  tlm_extension_base *clone() const override { return nullptr; }
  void copy_from(const tlm_extension_base &) override {}
  void free() override {}  // Embedded in FetchEntry.
};

class FetchEntry {
 public:
  explicit FetchEntry(uint32_t fetch_width)
      : ready_(false), bytes_(fetch_width * 4) {
    fetch_ext_.entry = this;
    packets_.reserve(fetch_width);
    payload_.set_command(tlm::TLM_READ_COMMAND);
    payload_.set_data_length(bytes_.size());
    payload_.set_data_ptr(bytes_.data());
    payload_.set_byte_enable_ptr(nullptr);
    payload_.set_byte_enable_length(0);
    payload_.set_mm(lv::mm::Static);
    payload_.set_extension(&ip_ext_);
    payload_.set_extension(&fetch_ext_);
    packets_.reserve(fetch_width);
  }

  void SetAddress(uint64_t addr) {
    payload_.set_address(addr);
    ip_ext_.ip = addr;
  }
  void AddPacket(Packet *packet) { packets_.push_back(packet); }
  void NotifyFill() {
    ready_ = true;
    for (uint32_t i = 0; i < packets_.size(); ++i) {
      uint8_t *bytes = bytes_.data() + i * 4;
      packets_[i]->iword =
          (bytes[3] << 24) | (bytes[2] << 16) | (bytes[1] << 8) | bytes[0];
    }
  }
  void Reset() {
    packets_.clear();
    ready_ = false;
  }

  bool ready() const { return ready_; }
  uint64_t address() const { return ip_ext_.ip; }
  tlm::tlm_generic_payload *payload() { return &payload_; }
  const std::vector<Packet *> &packets() const { return packets_; }

 private:
  bool ready_;
  std::vector<Packet *> packets_;
  std::vector<uint8_t> bytes_;
  lv::IpExtension ip_ext_;
  FetchEntryExtension fetch_ext_;
  // The payload releases its borrowed extensions during destruction.
  tlm::tlm_generic_payload payload_;
};

}  // namespace simtix::pipelined
