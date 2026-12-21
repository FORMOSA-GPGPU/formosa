// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <liblv/binding.h>
#include <liblv/common/tlm_sink.h>
#include <liblv/common/tlm_source.h>
#include <liblv/log.h>
#include <liblv/mm/static.h>
#include <liblv/schema.h>
#include <liblv/trace.h>
#include <lv/mmio/dma/dma.h>
#include <tlm.h>
#include <tlm_utils/simple_initiator_socket.h>
#include <tlm_utils/simple_target_socket.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>
#include <systemc>
#include <unordered_map>
#include <vector>

namespace dma {

namespace {

constexpr uint64_t kStartOffset = LV_DMA_OFF_START;
constexpr uint64_t kAddr0Offset = LV_DMA_OFF_ADDR0;
constexpr uint64_t kAddr1Offset = LV_DMA_OFF_ADDR1;
constexpr uint64_t kSizeOffset = LV_DMA_OFF_SIZE;
constexpr uint64_t kStatusOffset = LV_DMA_OFF_STATUS;

/* No transaction crosses a block of either port, so none is longer than the
 * smaller block; a port of block size 0 sets no limit. */
uint64_t max_transaction_bytes(uint64_t port0_block, uint64_t port1_block) {
  if (port0_block == 0) return port1_block;
  if (port1_block == 0) return port0_block;
  return std::min(port0_block, port1_block);
}

}  // namespace

/**
 * Dual-port DMA engine.
 *
 * CSR layout: START / ADDR0 / ADDR1 / signed SIZE / STATUS.
 * SIZE > 0 copies port0 → port1; SIZE < 0 copies port1 → port0.
 * Host DMA: port0 = Host Agent, port1 = fab_sys.
 * Device DMA: both ports on fab_sys.
 *
 * Each port has the block size of the memory behind it, 0 for memory without
 * blocks. Each transaction runs to the next block boundary of either port or
 * to the end of the copy, whichever comes first, so it never crosses a block
 * on either side (L2 contract). The read side and the write side each keep up
 * to `max_outstanding` transactions in flight; responses may return out of
 * order.
 */
class DMA : public sc_core::sc_module {
 public:
  using Target =
      tlm_utils::simple_initiator_socket<DMA>::base_target_socket_type;
  using Source = const tlm_utils::simple_target_socket<lv::TlmSink>;

  struct Param {
    int fifo_size = 16;
    int port0_block_size_bytes = 64;
    int port1_block_size_bytes = 64;
    int max_outstanding = 1;
    bool pftrace = false;

    LV_SCHEMA(DMA, Param, LV_FIELD(fifo_size, "Internal transaction FIFO size"),
              LV_FIELD(port0_block_size_bytes,
                       "Block size of port 0's memory in bytes, 0 for none; "
                       "no transaction crosses one of its blocks"),
              LV_FIELD(port1_block_size_bytes,
                       "Block size of port 1's memory in bytes, 0 for none; "
                       "no transaction crosses one of its blocks"),
              LV_FIELD(max_outstanding,
                       "Transactions each side keeps in flight (at least 1)"),
              LV_FIELD(pftrace, "Trace each transfer on a Perfetto track"))

    /**
     * @brief Validate the engine's limits before its port FIFOs and slots
     * are sized from them.
     * @return An unchanged copy of the valid configuration.
     * @throws lv::fatal_error If a block size is negative, both block sizes
     *         are 0, which would leave a transaction unbounded, or
     *         max_outstanding is below 1.
     */
    Param Validate() const {
      if (port0_block_size_bytes < 0 || port1_block_size_bytes < 0) {
        LV_FATAL(
            "DMA block sizes must not be negative, got port 0 {} and port 1 "
            "{}",
            port0_block_size_bytes, port1_block_size_bytes);
      }
      if (port0_block_size_bytes == 0 && port1_block_size_bytes == 0) {
        LV_FATAL("DMA needs a block size of 1 or more on at least one port");
      }
      if (max_outstanding < 1) {
        LV_FATAL("DMA parameter max_outstanding={} must be at least 1",
                 max_outstanding);
      }
      return *this;
    }
  };

  /**
   * @param name SystemC instance name.
   * @param param Engine limits; each port's request and response FIFOs hold
   *        max_outstanding transactions.
   * @throws lv::fatal_error If param fails Param::Validate().
   */
  DMA(const sc_core::sc_module_name &name, const Param &param);

  void set_port0_target(Target *t);
  Target *port0_target() const;
  void set_port1_target(Target *t);
  Target *port1_target() const;

  Source *slave_port() const;

 private:
  enum class Status : uint64_t {
    kIdle = LV_DMA_STATUS_IDLE,
    kBusy = LV_DMA_STATUS_BUSY,
    kDone = LV_DMA_STATUS_DONE,
    kBusError = LV_DMA_STATUS_BUS_ERROR,
    kInvalidDescriptor = LV_DMA_STATUS_INVALID_DESCRIPTOR,
  };

  void mmio_proc();
  bool start_transfer();
  void finish_transfer(Status terminal_status);

  /* One transaction: the engine owns its payload and data for the whole
   * simulation. The payload's memory manager never frees it. */
  struct Slot {
    std::vector<unsigned char> data;
    uint64_t dst = 0;
    bool in_flight = false;
    tlm::tlm_generic_payload trans;
  };

  /* The block size of port 0 or 1's memory; 0 for none. */
  uint64_t port_block_size_bytes(int port) const {
    return static_cast<uint64_t>(port == 0 ? param_.port0_block_size_bytes
                                           : param_.port1_block_size_bytes);
  }

  void drain_pending_transactions();
  Slot &acquire_slot();
  uint32_t in_flight_slot_id(const tlm::tlm_generic_payload *trans) const;
  Slot &slot_of(tlm::tlm_generic_payload *trans);
  void release_slot(tlm::tlm_generic_payload *trans);
  bool collect_read(int &in_flight);
  bool collect_write(int &in_flight);
  void read_proc();
  void write_proc();

  /* Validated first: the port FIFOs and slots below are sized from it. */
  const Param param_;

  lv::TlmSource port0_master_;
  lv::TlmSource port1_master_;
  lv::TlmSink slave_;

  uint64_t start_ = 0;
  uint64_t addr0_ = 0;
  uint64_t addr1_ = 0;
  int64_t size_ = 0;
  Status status_ = Status::kIdle;

  sc_core::sc_event start_event_;
  bool is_processing_ = false;
  bool transfer_failed_ = false;
  /* The read side has collected every response of the current transfer. */
  bool read_side_done_ = true;
  sc_core::sc_event read_side_done_event_;
  sc_core::sc_fifo<tlm::tlm_generic_payload *> trans_fifo_;
  /* Every transaction that can be alive at once: max_outstanding on each side
   * plus a full trans_fifo_. Built once; never resized. */
  std::vector<Slot> slots_;
  std::vector<uint32_t> free_slots_;
  /* Each slot's payload to its slot, so a response finds its transaction.
   * Built with the slots and never changed, so transactions in flight allocate
   * nothing. */
  std::unordered_map<const tlm::tlm_generic_payload *, uint32_t> slot_ids_;

  lv::TlmSource *read_master_ = nullptr;
  uint64_t *read_ptr_ = nullptr;
  uint64_t read_block_size_bytes_ = 0;
  lv::TlmSource *write_master_ = nullptr;
  uint64_t *write_ptr_ = nullptr;
  uint64_t write_block_size_bytes_ = 0;

  Target *port0_target_ = nullptr;
  Target *port1_target_ = nullptr;

  lv::trace::Track transfer_track_;
};

DMA::DMA(const sc_core::sc_module_name &name, const Param &param)
    : sc_core::sc_module(name),
      param_(param.Validate()),
      /* Each side never has more than max_outstanding requests issued or
       * responses unread, so the port FIFOs need no more room. */
      port0_master_("port0_master",
                    static_cast<uint32_t>(param_.max_outstanding)),
      port1_master_("port1_master",
                    static_cast<uint32_t>(param_.max_outstanding)),
      slave_("slave", nullptr),
      trans_fifo_(param_.fifo_size),
      slots_(2 * static_cast<size_t>(param_.max_outstanding) +
             static_cast<size_t>(param_.fifo_size)),
      transfer_track_(LV_NEW_MODULE_TRACK("Transfer")) {
  transfer_track_.set_enabled(param_.pftrace);
  const auto num_slots = static_cast<uint32_t>(slots_.size());
  free_slots_.reserve(num_slots);
  slot_ids_.reserve(num_slots);
  const uint64_t slot_bytes =
      max_transaction_bytes(port_block_size_bytes(0), port_block_size_bytes(1));
  /* Push in reverse so slot 0 is used first. */
  for (uint32_t id = num_slots; id-- > 0;) {
    slots_[id].data.resize(slot_bytes);
    auto &trans = slots_[id].trans;
    trans.set_mm(lv::mm::Static);
    slot_ids_.emplace(&trans, id);
    free_slots_.push_back(id);
  }
  SC_THREAD(mmio_proc);
  SC_THREAD(read_proc);
  SC_THREAD(write_proc);
}

void DMA::mmio_proc() {
  while (true) {
    auto *trans = slave_.req_port->read();
    const auto cmd = trans->get_command();
    const auto addr = trans->get_address();
    auto *data_ptr = reinterpret_cast<uint64_t *>(trans->get_data_ptr());

    if (data_ptr == nullptr ||
        trans->get_data_length() != LV_DMA_REGISTER_BYTES) {
      trans->set_response_status(tlm::TLM_BURST_ERROR_RESPONSE);
      slave_.resp_port->write(trans);
      continue;
    }

    if (cmd == tlm::TLM_READ_COMMAND) {
      switch (addr) {
        case kStartOffset:
          *data_ptr = start_;
          break;
        case kAddr0Offset:
          *data_ptr = addr0_;
          break;
        case kAddr1Offset:
          *data_ptr = addr1_;
          break;
        case kSizeOffset:
          *data_ptr = static_cast<uint64_t>(size_);
          break;
        case kStatusOffset:
          *data_ptr = static_cast<uint64_t>(status_);
          break;
        default:
          trans->set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
          slave_.resp_port->write(trans);
          continue;
      }
    } else if (cmd == tlm::TLM_WRITE_COMMAND) {
      if (is_processing_) {
        /* Second START while busy: reject MMIO, keep Busy status. */
        trans->set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
        slave_.resp_port->write(trans);
        continue;
      }
      switch (addr) {
        case kStartOffset:
          start_ = *data_ptr ? 1 : 0;
          if (start_ && !start_transfer()) {
            trans->set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
            slave_.resp_port->write(trans);
            continue;
          }
          break;
        case kAddr0Offset:
          addr0_ = *data_ptr;
          break;
        case kAddr1Offset:
          addr1_ = *data_ptr;
          break;
        case kSizeOffset:
          size_ = *reinterpret_cast<int64_t *>(data_ptr);
          break;
        case kStatusOffset:
          trans->set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
          slave_.resp_port->write(trans);
          continue;
        default:
          trans->set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
          slave_.resp_port->write(trans);
          continue;
      }
    } else {
      SC_REPORT_ERROR("TLM-2", "Illegal transaction command received by DMA");
    }

    trans->set_response_status(tlm::TLM_OK_RESPONSE);
    slave_.resp_port->write(trans);
  }
}

bool DMA::start_transfer() {
  if (size_ == 0) {
    LV_TRACE_INSTANT(transfer_track_, "DMA", "Empty transfer",
                     LV_TRACE_ARG("addr0", addr0_),
                     LV_TRACE_ARG("addr1", addr1_));
    start_ = 0;
    status_ = Status::kDone;
    return true;
  }
  if (size_ == std::numeric_limits<int64_t>::min()) {
    LV_TRACE_INSTANT(transfer_track_, "DMA", "Invalid descriptor",
                     LV_TRACE_ARG("addr0", addr0_),
                     LV_TRACE_ARG("addr1", addr1_));
    start_ = 0;
    status_ = Status::kInvalidDescriptor;
    return false;
  }

  if (size_ > 0) {
    read_master_ = &port0_master_;
    write_master_ = &port1_master_;
    read_ptr_ = &addr0_;
    write_ptr_ = &addr1_;
    read_block_size_bytes_ = port_block_size_bytes(0);
    write_block_size_bytes_ = port_block_size_bytes(1);
  } else {
    read_master_ = &port1_master_;
    write_master_ = &port0_master_;
    read_ptr_ = &addr1_;
    write_ptr_ = &addr0_;
    read_block_size_bytes_ = port_block_size_bytes(1);
    write_block_size_bytes_ = port_block_size_bytes(0);
    size_ = -size_;
  }

  LV_TRACE_BEGIN(
      transfer_track_, "DMA", "Transfer", LV_TRACE_ARG("src", *read_ptr_),
      LV_TRACE_ARG("dst", *write_ptr_), LV_TRACE_ARG("bytes", size_),
      LV_TRACE_ARG("direction", std::string_view(read_master_ == &port0_master_
                                                     ? "port0->port1"
                                                     : "port1->port0")));
  transfer_failed_ = false;
  read_side_done_ = false;
  status_ = Status::kBusy;
  is_processing_ = true;
  start_event_.notify();
  return true;
}

/* Called once per transfer, by the write side after the read side is done. */
void DMA::finish_transfer(Status terminal_status) {
  if (terminal_status == Status::kBusError) {
    LV_TRACE_INSTANT(transfer_track_, "DMA", "Bus error");
  }
  LV_TRACE_END(transfer_track_);
  status_ = terminal_status;
  is_processing_ = false;
  start_ = 0;
  size_ = 0;
}

DMA::Slot &DMA::acquire_slot() {
  if (free_slots_.empty()) {
    LV_FATAL("{}: no free DMA slot; more than {} transactions are alive",
             name(), slots_.size());
  }
  const uint32_t id = free_slots_.back();
  free_slots_.pop_back();
  Slot &slot = slots_[id];
  slot.in_flight = true;
  return slot;
}

/* Every payload on the engine's ports belongs to a slot in flight. */
uint32_t DMA::in_flight_slot_id(const tlm::tlm_generic_payload *trans) const {
  const auto it = slot_ids_.find(trans);
  if (it == slot_ids_.end() || !slots_[it->second].in_flight) {
    LV_FATAL("{}: a DMA payload is not in flight", name());
  }
  return it->second;
}

DMA::Slot &DMA::slot_of(tlm::tlm_generic_payload *trans) {
  return slots_[in_flight_slot_id(trans)];
}

void DMA::release_slot(tlm::tlm_generic_payload *trans) {
  const uint32_t id = in_flight_slot_id(trans);
  trans->release();
  if (trans->get_ref_count() != 0) {
    LV_FATAL("{}: a target still holds a DMA payload", name());
  }
  /* Like lv::mm::Pool, drop auto extensions before the payload is reused. */
  trans->reset();
  slots_[id].in_flight = false;
  free_slots_.push_back(id);
}

void DMA::drain_pending_transactions() {
  while (trans_fifo_.num_available() > 0) {
    auto *trans = trans_fifo_.read();
    if (trans != nullptr) release_slot(trans);
  }
}

/* Waits for one read response and hands it to the write side.
 * Returns false on a bus error. */
bool DMA::collect_read(int &in_flight) {
  auto *trans = read_master_->resp_port->read();
  --in_flight;
  if (trans->get_response_status() != tlm::TLM_OK_RESPONSE) {
    release_slot(trans);
    transfer_failed_ = true;
    return false;
  }
  if (transfer_failed_) {
    release_slot(trans);
  } else {
    trans_fifo_.write(trans);
  }
  return true;
}

/* Waits for one write response. Returns false on a bus error. */
bool DMA::collect_write(int &in_flight) {
  auto *trans = write_master_->resp_port->read();
  --in_flight;
  const bool success = trans->get_response_status() == tlm::TLM_OK_RESPONSE;
  const auto chunk = static_cast<int64_t>(trans->get_data_length());
  release_slot(trans);
  if (!success) {
    transfer_failed_ = true;
    return false;
  }
  /* Responses may complete out of order, so ADDR advances by bytes done. */
  *write_ptr_ += static_cast<uint64_t>(chunk);
  size_ -= chunk;
  return true;
}

namespace {

/* Bytes from addr to its next block boundary; a block size of 0 has none. */
int64_t room_in_block(uint64_t addr, uint64_t block) {
  if (block == 0) return std::numeric_limits<int64_t>::max();
  return static_cast<int64_t>(block - (addr % block));
}

/* Stop at the nearer block boundary of the two sides (L2 contract). */
int64_t next_chunk(uint64_t read_addr, uint64_t read_block, uint64_t write_addr,
                   uint64_t write_block, int64_t remaining) {
  return std::min({remaining, room_in_block(read_addr, read_block),
                   room_in_block(write_addr, write_block)});
}

}  // namespace

/* Issues reads until max_outstanding are in flight, then waits for one
 * response before issuing the next. With one in flight this is a strict
 * read-wait-read sequence. */
void DMA::read_proc() {
  while (true) {
    wait(start_event_);
    int64_t pkt_left = size_;
    /* write_ptr_ lags while writes are in flight; track destination cursor
     * so chunk sizing never crosses a block on either side. */
    uint64_t write_cursor = *write_ptr_;
    int in_flight = 0;
    bool read_error = false;
    while (pkt_left > 0 && !transfer_failed_) {
      if (in_flight == param_.max_outstanding) {
        read_error |= !collect_read(in_flight);
        continue;
      }
      const int64_t chunk =
          next_chunk(*read_ptr_, read_block_size_bytes_, write_cursor,
                     write_block_size_bytes_, pkt_left);
      Slot &slot = acquire_slot();
      slot.dst = write_cursor;
      auto &trans = slot.trans;
      trans.acquire();
      trans.set_command(tlm::TLM_READ_COMMAND);
      trans.set_address(*read_ptr_);
      trans.set_data_ptr(slot.data.data());
      trans.set_data_length(static_cast<unsigned int>(chunk));
      trans.set_streaming_width(static_cast<unsigned int>(chunk));
      trans.set_byte_enable_ptr(nullptr);
      trans.set_byte_enable_length(0);
      trans.set_response_status(tlm::TLM_INCOMPLETE_RESPONSE);
      read_master_->req_port->write(&trans);
      ++in_flight;
      *read_ptr_ += static_cast<uint64_t>(chunk);
      write_cursor += static_cast<uint64_t>(chunk);
      pkt_left -= chunk;
    }
    /* Collect every response so none leaks into the next transfer. */
    while (in_flight > 0) read_error |= !collect_read(in_flight);
    if (read_error) trans_fifo_.write(nullptr);
    read_side_done_ = true;
    read_side_done_event_.notify();
  }
}

/* Writes each chunk to the destination it was read for, keeping up to
 * max_outstanding writes in flight, and finishes the transfer once every
 * write has completed. */
void DMA::write_proc() {
  while (true) {
    wait(start_event_);
    const int64_t total = size_;
    int64_t issued = 0;
    int in_flight = 0;
    bool failed = false;
    while (true) {
      const bool all_issued = issued == total;
      if (in_flight > 0 &&
          (in_flight == param_.max_outstanding || all_issued || failed)) {
        failed |= !collect_write(in_flight);
        continue;
      }
      if (failed || all_issued) break;
      auto *trans = trans_fifo_.read();
      if (trans == nullptr || transfer_failed_) {
        if (trans != nullptr) release_slot(trans);
        failed = true;
        continue;
      }
      const int64_t chunk = static_cast<int64_t>(trans->get_data_length());
      trans->set_command(tlm::TLM_WRITE_COMMAND);
      trans->set_address(slot_of(trans).dst);
      trans->set_data_length(static_cast<unsigned int>(chunk));
      trans->set_streaming_width(static_cast<unsigned int>(chunk));
      trans->set_response_status(tlm::TLM_INCOMPLETE_RESPONSE);
      write_master_->req_port->write(trans);
      ++in_flight;
      issued += chunk;
    }
    if (!failed) {
      finish_transfer(Status::kDone);
      continue;
    }
    /* Let the read side drain before the next START can reuse the FIFO. */
    while (!read_side_done_) {
      if (trans_fifo_.num_available() > 0) {
        auto *trans = trans_fifo_.read();
        if (trans != nullptr) release_slot(trans);
      } else {
        wait(trans_fifo_.data_written_event() | read_side_done_event_);
      }
    }
    /* The read side's last FIFO write becomes readable only in the update
     * phase after it reports done; wait for it before the final drain. */
    wait(sc_core::SC_ZERO_TIME);
    drain_pending_transactions();
    finish_transfer(Status::kBusError);
  }
}

void DMA::set_port0_target(Target *t) {
  port0_target_ = t;
  port0_master_.set_target(t);
}

DMA::Target *DMA::port0_target() const { return port0_target_; }

void DMA::set_port1_target(Target *t) {
  port1_target_ = t;
  port1_master_.set_target(t);
}

DMA::Target *DMA::port1_target() const { return port1_target_; }

DMA::Source *DMA::slave_port() const { return &slave_.port; }

LV_BINDING(dma, DMA)
    .constructor(
        [](const char *name, const DMA::Param &param) {
          return std::make_shared<DMA>(name, param);
        },
        lv::params("name", "param"), lv::doc("Create a dual-port DMA engine"))
    .property("port0_target", &DMA::port0_target, &DMA::set_port0_target,
              lv::doc("Port 0 memory target"))
    .property("port1_target", &DMA::port1_target, &DMA::set_port1_target,
              lv::doc("Port 1 memory target"))
    .property("slave_port", &DMA::slave_port, lv::doc("DMA CSR MMIO slave"));

}  // namespace dma
