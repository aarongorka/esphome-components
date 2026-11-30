#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_idf_version.h"
#include "esphome/core/component.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif

// ---------------------------------------------------------------------------
// Scan backend selection (compile time).
//
// Hardware-timer scanning is only built for chips it has been written for.
// Every other platform keeps the FreeRTOS task scan, which works anywhere.
// To add a chip, add it to the variant test below and check the notes in
// vape_led.cpp (single core assumption, gpio_ll API, ISR placement).
// ---------------------------------------------------------------------------
#if defined(USE_ESP32) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0) &&   \
    (defined(USE_ESP32_VARIANT_ESP32C3) || defined(CONFIG_IDF_TARGET_ESP32C3))
#define VAPE_LED_HAS_TIMER 1
#include "driver/gptimer.h"
#endif

namespace esphome {
namespace vape_led {

/*
 * Charlieplexed LED display, as found in disposable vapes.
 *
 * The display is described entirely from YAML:
 *   - pads:    the GPIO for each pad (pad 1..N), N = 2..8
 *   - digits:  7-segment digits, leftmost first, each segment an [anode,
 * cathode] pad pair
 *   - symbols: named icons, each one or more [anode, cathode] pairs
 *
 * ALL pad numbers in the public API are 1-based, matching the numbering in
 * YAML.
 */
class VapeLEDComponent : public PollingComponent {
public:
  static constexpr uint8_t MAX_PADS = 8;
  static constexpr uint8_t SEGMENTS_PER_DIGIT = 7;

  // Digit values: 0..9 = numerals, DIGIT_DASH = "-", anything else blanks the
  // digit.
  static constexpr uint8_t DIGIT_DASH = 10;
  static constexpr uint8_t DIGIT_BLANK = 255;

  // Bit order: A, B, C, D, E, F, G (A is bit 6).
  static constexpr uint8_t DIGIT_MAP[10] = {
      0b1111110, // 0
      0b0110000, // 1
      0b1101101, // 2
      0b1111001, // 3
      0b0110011, // 4
      0b1011011, // 5
      0b1011111, // 6
      0b1110000, // 7
      0b1111111, // 8
      0b1111011  // 9
  };

  using writer_t = std::function<void(VapeLEDComponent &)>;

  // ---- Component ----
  void setup() override;
  void dump_config() override;
  void update() override;
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

  // ---- Configuration (called by generated code) ----
  void set_pad_count(uint8_t count);
  void set_pad_gpio(uint8_t pad, uint8_t gpio);
  // digit 0 is the leftmost; segment 0..6 = A..G.
  void set_digit_segment(uint8_t digit, uint8_t segment, uint8_t anode,
                         uint8_t cathode);
  void add_symbol_segment(const std::string &name, uint8_t anode,
                          uint8_t cathode);
  void set_writer(writer_t &&writer) { this->writer_ = std::move(writer); }
  // If true, the staging buffer is cleared before each writer call.
  void set_auto_clear(bool enabled) { this->auto_clear_ = enabled; }

  // ---- Tuning ----
  // Time each anode row is held per frame, in microseconds.
  void set_slot_us(uint32_t us);
  void set_row_us(uint8_t pad, uint32_t us);
  // Idle time between frames. Only used by the hardware-timer scan; the task
  // scan has a fixed gap of one RTOS tick.
  void set_frame_gap_us(uint32_t us) { this->frame_gap_us_ = us; }
  // Force the FreeRTOS task scan even where a timer scan is available.
  void set_force_task(bool force) { this->force_task_ = force; }
  // True if this display is scanned by the hardware timer.
  bool uses_timer() const { return this->use_timer_; }

  // ---- Drawing ----
  void clear();
  void set_all(bool enabled); // every mapped segment

  // Raw access by pad pair.
  void set_segment(uint8_t anode, uint8_t cathode, bool enabled);
  bool is_segment_on(uint8_t anode, uint8_t cathode) const;

  // Walk every mapped segment (digits first, then symbols) by index.
  uint16_t segment_count() const;
  void set_segment_index(uint16_t index, bool enabled);

  // Digits: position 0 is the leftmost.
  uint8_t digit_count() const { return this->digits_.size(); }
  void set_digit(uint8_t position, uint8_t digit);
  // Convenience for two-digit displays.
  void set_number(uint8_t left, uint8_t right);
  // Right-aligned across all digits, clamped to what fits.
  void show_value(int value, bool leading_zero = false);
  // Rounds to the nearest integer. NaN and +/-infinity show dashes.
  void show_value(double value, bool leading_zero = false);
  void show_dashes();

  // Symbols, by the name used in YAML.
  void set_symbol(const std::string &name, bool enabled);
  // Lights the first `level` segments of the symbol, in YAML order (e.g. a
  // droplet or bar).
  void set_symbol_level(const std::string &name, uint8_t level);

  // ---- Raw pin testing (pauses scanning) ----
  // One char per pad: H, L, Z (floating), U (pull-up input), D (pull-down
  // input).
  void set_pins(const std::string &states);
  void stop_raw();

protected:
  struct Segment {
    uint8_t anode{0};
    uint8_t cathode{0};
  };
  struct Symbol {
    std::string name;
    std::vector<Segment> segments;
  };

  static void scan_task_trampoline_(void *arg);
  void scan_loop_();
  void drive_row_(uint8_t row, uint8_t low_cols);
  void release_all_();
  void apply_pins_(const std::string &states);

  // Internal pad numbers are 0-based. None of these publish.
  void put_(uint8_t anode, uint8_t cathode, bool enabled);
  void put_digit_(uint8_t position, uint8_t digit);
  const Symbol *find_symbol_(const std::string &name);
  // Copy the staging buffer to the scan task, unless the display lambda is
  // running.
  void publish_();

  uint8_t pad_count_{6};
  gpio_num_t pads_[MAX_PADS] = {GPIO_NUM_0, GPIO_NUM_1, GPIO_NUM_2, GPIO_NUM_3,
                                GPIO_NUM_4, GPIO_NUM_5, GPIO_NUM_6, GPIO_NUM_7};
  // Slot time per anode row, indexed by pad.
  std::atomic<uint32_t> row_us_[MAX_PADS] = {1500, 1500, 1500, 1500,
                                             1500, 1500, 1500, 1500};

  std::vector<std::array<Segment, SEGMENTS_PER_DIGIT>> digits_;
  std::vector<Symbol> symbols_;

  // Staging buffer (main task only). Row = anode pad, bit = cathode pad.
  uint8_t pending_[MAX_PADS] = {};
  bool in_writer_{false};
  bool auto_clear_{false};
  bool warned_unknown_symbol_{false};
  writer_t writer_{nullptr};

  // Live rows read by the scan task.
  std::atomic<uint8_t> live_[MAX_PADS] = {};
  std::atomic<bool> raw_mode_{false};

  SemaphoreHandle_t pin_mutex_{nullptr};
  TaskHandle_t scan_task_{nullptr};

  bool use_timer_{false};
  bool force_task_{false};
  uint32_t frame_gap_us_{1000};

#ifdef VAPE_LED_HAS_TIMER
  // One shared hardware timer drives every display on a timer-capable chip.
  static constexpr uint8_t MAX_TIMER_INSTANCES = 4;
  static constexpr uint32_t IDLE_POLL_US =
      2000; // frame period while nothing is lit

  bool start_timer_scan_();
  void timer_prepare_pins_();
  void isr_step_(uint64_t now);
  void isr_drive_row_(uint8_t row, uint8_t low_cols);
  void isr_release_all_();
  static bool on_alarm_(gptimer_handle_t timer,
                        const gptimer_alarm_event_data_t *event,
                        void *user_ctx);

  static VapeLEDComponent *timer_instances_[MAX_TIMER_INSTANCES];
  static std::atomic<uint8_t> timer_instance_count_;
  static gptimer_handle_t timer_;

  uint64_t due_us_{0}; // when this display next needs attention
  uint8_t next_row_{0};
  bool drove_in_frame_{false};
#endif
};

} // namespace vape_led
} // namespace esphome
