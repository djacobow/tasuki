#pragma once

#include <algorithm>
#include <utility>

#include "application.h"
#include "io.hpp"
#include "sd_inspect.h"

namespace app {


  namespace hal = tasuki::hal;
  namespace spi = hal::spi;

  // Read-only `sd` diagnostics over the generated SD card (app.io.yaml
  // `sd0`, a storage::sd::SpiCard the io runtime initializes and ticks):
  // after the CSD, report the CID, compare repeated CRC-checked reads at
  // 250 kHz and 1 MHz, and describe the partition layout. This module adds
  // console commands and output through the session's observer.
  class SdProbe : public core::Module<SdProbe, Event> {
    using Session = tasuki::storage::sd::Session;

    static constexpr std::uint32_t kStartupHz = Session::kStartupHz;
    static constexpr std::uint32_t kReadHz = Session::kDataHz;
    static constexpr std::uint32_t kReadRepeats = 3;
    static constexpr std::size_t kSectorSize = 512;

   public:
    explicit SdProbe(gen::Io::Sd0& card) : sd_card_(card) {
      sd_card_.observe(Diagnostics());
    }

    static constexpr const char* name() { return "sd"; }

    static constexpr auto commands() {
      return std::array{
          TASUKI_COMMAND(SdProbe, Probe, "probe",
                         "Identify SD, CRC-check sectors and inspect "
                         "filesystem (read-only)"),
          TASUKI_COMMAND(SdProbe, ResetBus, "reset",
                         "Reset SPI controller; unmount first, then sd probe"),
          TASUKI_COMMAND(SdProbe, Stats, "stats",
                         "SPI polls and DMA payload counters (since startup)")};
    }

    // The probe's and reset's lines go to whoever asked (best effort: they
    // come as the card session works), until its report ends.
    core::Status Probe() {
      if (CardSession().request() != hal::Status::ok) {
        return core::Status::busy;
      }
      reply_ = this->scheduler().reply_to();
      return core::Status::ok;
    }

    core::Status ResetBus() {
      if (CardSession().reset() != hal::Status::ok) {
        return core::Status::busy;
      }
      reply_ = this->scheduler().reply_to();
      return core::Status::ok;
    }

    core::Status Stats() {
      [[maybe_unused]] const auto counters = sd_card_.controller().counters();
      I_("SPI1 IRQs={} polls={} DMA chunks={}"
         " bytes={}",
         sd_card_.controller().interrupts(), counters.polls,
         counters.dma_chunks, counters.dma_bytes);
      I_("SPI1 faulted={}; SD ready={}; last error={}",
         sd_card_.faulted() ? "yes" : "no",
         CardSession().ready() ? "yes" : "no", CardSession().error());
      return core::Status::ok;
    }

    // File-scope wiring only takes the session's address; no card access.
    tasuki::storage::BlockDevice block_device() {
      return sd_card_.block_device();
    }

   private:
    Session& CardSession() { return sd_card_.session(); }

    Session::Observer Diagnostics() {
      return {this,
              [](void* p) { static_cast<SdProbe*>(p)->Started(); },
              [](void* p, std::uint32_t command,
                 std::span<const std::uint8_t> data) {
                return static_cast<SdProbe*>(p)->Next(command, data);
              },
              [](void* p, bool success) {
                static_cast<SdProbe*>(p)->Report(success);
              },
              [](void* p, hal::Status status) {
                static_cast<SdProbe*>(p)->ResetReport(status);
              },
              [](void* p, std::uint32_t sector) {
                static_cast<SdProbe*>(p)->ReadFailure(sector);
              },
              [](void* p, std::uint32_t sector,
                 const tasuki::storage::sd::Transport::WriteDiagnostics& d) {
                static_cast<SdProbe*>(p)->WriteFailure(sector, d);
              }};
    }

    void ReadFailure(std::uint32_t sector) {
      E_("SD read LBA {}: {}; reinitialization required", sector,
         CardSession().error());
    }

    void WriteFailure(
        std::uint32_t sector,
        const tasuki::storage::sd::Transport::WriteDiagnostics& d) {
      E_("SD write LBA {} CMD{}: {} after {}"
         " actions; R1 {02x} {02x} token {02x}"
         " ready {02x} status {02x} {02x}",
         sector, d.command, enum_name(d.status),
         static_cast<std::uint32_t>(d.completed_actions),
         static_cast<std::uint32_t>(d.response[0]),
         static_cast<std::uint32_t>(d.response[1]),
         static_cast<std::uint32_t>(d.accepted[0]),
         static_cast<std::uint32_t>(d.ready.back()),
         static_cast<std::uint32_t>(d.card_status[0]),
         static_cast<std::uint32_t>(d.card_status[1]));
    }

    void Started() {
      reads_ = 0;
      partition_index_ = 0;
      lba_ = 0;
    }

    void ResetReport(hal::Status status) {
      auto in = this->scheduler().enter(std::exchange(reply_, {}));
      I_("SPI1 reset: {}; SD requires sd probe", enum_name(status));
    }

    void Report(bool success) {
      auto in = this->scheduler().enter(std::exchange(reply_, {}));
      if (success) {
        I_("SD inspection complete: CRC verified, repeated reads match "
           "(read-only)");
        I_("SD ready: SPI1 {} Hz, OCR 0x{08x}"
           " (read-only probe)",
           sd_card_.rate(), CardSession().ocr());
      } else {
        if (const auto init = CardSession().initialization();
            init && init->status != hal::Status::ok) {
          const auto& r = init->response;
          E_("SD initialization failed at CMD{}: {} after {} ACMD41 tries; "
             "read {02x} {02x} {02x} {02x} {02x} {02x} {02x} {02x}",
             init->command, enum_name(init->status), init->attempts, r[0], r[1],
             r[2], r[3], r[4], r[5], r[6], r[7]);
          return;
        }
        const auto result = CardSession().last_transfer();
        const auto rx = CardSession().wire();
        E_("SD probe failed at CMD{}: {} ({}); first bytes {02x}"
           " {02x} {02x} {02x}",
           CardSession().command(), CardSession().error(),
           result ? enum_name(result->status) : "no completion",
           static_cast<std::uint32_t>(rx[0]), static_cast<std::uint32_t>(rx[1]),
           static_cast<std::uint32_t>(rx[2]),
           static_cast<std::uint32_t>(rx[3]));
      }
    }

    // After the CSD (9), report the CID (10), then run repeated sector reads
    // (17) and the partition walk.
    Session::Step Next(std::uint32_t command,
                       std::span<const std::uint8_t> data) {
      auto in = this->scheduler().enter(reply_);
      using Kind = Session::Step::Kind;
      if (command == 9) {
        card_ = CardSession().card();
        I_("SD capacity: {} MiB, sectors 0x{08x}{08x}"
           ", maximum clock {} Hz",
           static_cast<std::uint32_t>(card_.sectors / 2048),
           static_cast<std::uint32_t>(card_.sectors >> 32),
           static_cast<std::uint32_t>(card_.sectors), card_.maximum_hz);
        return {Kind::read, 10};
      }
      if (command == 10) {
        const auto cid = data;
        // Sanitize untrusted card text before placing it on the console.
        std::array<char, 6> product{};
        std::array<char, 3> oem{};
        for (std::size_t i = 0; i < 5; ++i) {
          product[i] = Printable(cid[i + 3]);
        }
        oem[0] = Printable(cid[1]);
        oem[1] = Printable(cid[2]);
        const auto serial = (std::uint32_t{cid[9]} << 24) |
                            (std::uint32_t{cid[10]} << 16) |
                            (std::uint32_t{cid[11]} << 8) | cid[12];
        I_("SD CID: manufacturer 0x{02x}"
           ", OEM {}, product {}, revision {}.{}"
           ", serial {08x}, date {}-{02}",
           static_cast<std::uint32_t>(cid[0]), oem.data(), product.data(),
           static_cast<std::uint32_t>(cid[8] >> 4),
           static_cast<std::uint32_t>(cid[8] & 15), serial,
           2000u + ((std::uint32_t{cid[13] & 15u} << 4) | (cid[14] >> 4)),
           static_cast<std::uint32_t>(cid[14] & 15));
        return {Kind::read, 17, lba_};
      }
      if (reads_ == 0) {
        std::copy(data.begin(), data.end(), sector_.begin());
      } else if (!std::equal(data.begin(), data.end(), sector_.begin())) {
        return {Kind::fail, 0, 0, "sector changed between repeated reads"};
      }
      ++reads_;
      if (reads_ == kReadRepeats) {
        I_("SD LBA {}: {} CRC-checked reads at {}"
           " Hz match",
           lba_, kReadRepeats, sd_card_.rate());
        (void)sd_card_.speed(std::min(kReadHz, card_.maximum_hz));
      } else if (reads_ == 2 * kReadRepeats) {
        I_("SD LBA {}: {} CRC-checked reads at {}"
           " Hz match slow baseline",
           lba_, kReadRepeats, sd_card_.rate());
        if (Inspect()) {
          return {Kind::finish};
        }
      }
      return {Kind::read, 17, lba_};
    }

    static char Printable(std::uint8_t c) {
      return c >= 32 && c <= 126 ? static_cast<char>(c) : '?';
    }

    void ReportVolume(std::uint64_t available) {
      if (auto fs = sd::fat(sector_, available)) {
        I_("SD LBA {}: {} BPB, {} sectors, {}"
           " bytes/cluster, {} clusters (not mounted)",
           lba_, fs->name, fs->sectors, fs->cluster_bytes, fs->clusters);
      } else if (sd::exfat(sector_)) {
        I_("SD LBA {}: exFAT signature (not validated or mounted)", lba_);
      } else {
        I_("SD LBA {}: unknown/unsupported filesystem or invalid BPB", lba_);
      }
    }

    // Returns true when the walk is finished; otherwise lba_ names the next
    // partition to read at the startup rate.
    bool Inspect() {
      if (lba_ == 0) {
        if (sd::fat(sector_, card_.sectors) || sd::exfat(sector_)) {
          I_("SD layout: filesystem directly in sector 0 (no partition table)");
          ReportVolume(card_.sectors);
          return true;
        }
        auto partitions = sd::partitions(sector_, card_.sectors);
        if (!partitions) {
          I_("SD layout: no valid primary MBR or recognized filesystem boot "
             "sector");
          return true;
        }
        partitions_ = *partitions;
        for (std::size_t i = 0; i < partitions_.size(); ++i) {
          const auto& part = partitions_[i];
          if (part.type) {
            I_("SD partition {}: type 0x{02x}, LBA {}"
               ", {} sectors",
               static_cast<std::uint32_t>(i + 1),
               static_cast<std::uint32_t>(part.type), part.start, part.sectors);
          }
        }
      } else {
        ReportVolume(partitions_[partition_index_ - 1].sectors);
      }
      while (partition_index_ < partitions_.size()) {
        const auto& part = partitions_[partition_index_++];
        if (!part.type) {
          continue;
        }
        if (part.type == 0xee || part.type == 5 || part.type == 0x0f ||
            part.type == 0x85) {
          I_("SD GPT/extended partition traversal is not implemented");
          continue;
        }
        lba_ = part.start;
        reads_ = 0;
        (void)sd_card_.speed(kStartupHz);
        return false;
      }
      return true;
    }

    gen::Io::Sd0& sd_card_;
    std::array<std::uint8_t, kSectorSize> sector_{};
    std::array<sd::Partition, 4> partitions_{};
    sd::Card card_{};
    std::size_t partition_index_ = 0;
    std::uint32_t lba_ = 0, reads_ = 0;
    core::ReplyTo reply_{};  // who asked for the probe or reset
  };


}  // namespace app
