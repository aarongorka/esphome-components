#include "vape_led.h"

#include <cmath>

#include "driver/gpio.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome {
namespace vape_led {

static const char *const TAG = "vape_led";

// Out-of-class definition for pre-C++17 toolchains (harmless in C++17).
constexpr uint8_t VapeLEDComponent::DIGIT_MAP[10];

static inline void pin_hiz(gpio_num_t gpio) {
  gpio_set_direction(gpio, GPIO_MODE_INPUT);
  gpio_set_pull_mode(gpio, GPIO_FLOATING);
}

static inline void pin_out(gpio_num_t gpio, bool high) {
  // Set the level first so the pin doesn't glitch when it becomes an output.
  gpio_set_pull_mode(gpio, GPIO_FLOATING);
  gpio_set_level(gpio, high ? 1 : 0);
  gpio_set_direction(gpio, GPIO_MODE_OUTPUT);
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

void VapeLEDComponent::setup() {
  this->pin_mutex_ = xSemaphoreCreateMutex();
  this->release_all_();

  // Scanning happens in its own task, so ESPHome's loop() isn't needed.
  this->disable_loop();

  xTaskCreate(&VapeLEDComponent::scan_task_trampoline_, "vape_led", 2048, this,
              1, &this->scan_task_);

  ESP_LOGI(TAG, "Initialized %u-pad LED display driver", this->pad_count_);
}

void VapeLEDComponent::dump_config() {
  ESP_LOGCONFIG(TAG, "Vape LED display:");
  LOG_UPDATE_INTERVAL(this);
  ESP_LOGCONFIG(TAG, "  Lambda: %s, auto clear: %s",
                YESNO(this->writer_ != nullptr), YESNO(this->auto_clear_));
  for (uint8_t i = 0; i < this->pad_count_; i++)
    ESP_LOGCONFIG(TAG, "  Pad %u: GPIO%d, slot %u us", i + 1,
                  (int)this->pads_[i], (unsigned)this->row_us_[i].load());
  ESP_LOGCONFIG(TAG, "  Digits: %u", (unsigned)this->digits_.size());
  for (const auto &sym : this->symbols_)
    ESP_LOGCONFIG(TAG, "  Symbol '%s': %u segment(s)", sym.name.c_str(),
                  (unsigned)sym.segments.size());
}

void VapeLEDComponent::update() {
  // Without a lambda, the display is driven directly (e.g. from other lambdas).
  if (this->writer_ == nullptr)
    return;

  if (this->auto_clear_) {
    for (uint8_t i = 0; i < MAX_PADS; i++)
      this->pending_[i] = 0;
  }

  this->in_writer_ = true;
  this->writer_(*this);
  this->in_writer_ = false;

  this->publish_();
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

void VapeLEDComponent::set_pad_count(uint8_t count) {
  if (count >= 2 && count <= MAX_PADS)
    this->pad_count_ = count;
}

void VapeLEDComponent::set_pad_gpio(uint8_t pad, uint8_t gpio) {
  if (pad >= 1 && pad <= MAX_PADS)
    this->pads_[pad - 1] = static_cast<gpio_num_t>(gpio);
}

void VapeLEDComponent::set_digit_segment(uint8_t digit, uint8_t segment,
                                         uint8_t anode, uint8_t cathode) {
  if (segment >= SEGMENTS_PER_DIGIT || anode < 1 || cathode < 1 ||
      anode > MAX_PADS || cathode > MAX_PADS || anode == cathode)
    return;
  if (digit >= this->digits_.size())
    this->digits_.resize(digit + 1);
  this->digits_[digit][segment] = Segment{static_cast<uint8_t>(anode - 1),
                                          static_cast<uint8_t>(cathode - 1)};
}

void VapeLEDComponent::add_symbol_segment(const std::string &name,
                                          uint8_t anode, uint8_t cathode) {
  if (anode < 1 || cathode < 1 || anode > MAX_PADS || cathode > MAX_PADS ||
      anode == cathode)
    return;
  const Segment seg{static_cast<uint8_t>(anode - 1),
                    static_cast<uint8_t>(cathode - 1)};
  for (auto &sym : this->symbols_) {
    if (sym.name == name) {
      sym.segments.push_back(seg);
      return;
    }
  }
  this->symbols_.push_back(Symbol{name, {seg}});
}

void VapeLEDComponent::set_slot_us(uint32_t us) {
  for (uint8_t i = 0; i < MAX_PADS; i++)
    this->row_us_[i].store(us);
}

void VapeLEDComponent::set_row_us(uint8_t pad, uint32_t us) {
  if (pad >= 1 && pad <= MAX_PADS)
    this->row_us_[pad - 1].store(us);
}

// ---------------------------------------------------------------------------
// Scanning
// ---------------------------------------------------------------------------

void VapeLEDComponent::scan_task_trampoline_(void *arg) {
  static_cast<VapeLEDComponent *>(arg)->scan_loop_();
}

void VapeLEDComponent::release_all_() {
  for (uint8_t i = 0; i < this->pad_count_; i++)
    pin_hiz(this->pads_[i]);
}

// Row = HIGH pad. low_cols is a bitmask of pads to pull LOW.
// Order matters: float first, then LOW, then HIGH last, to avoid ghosting.
void VapeLEDComponent::drive_row_(uint8_t row, uint8_t low_cols) {
  for (uint8_t i = 0; i < this->pad_count_; i++) {
    if (i != row && !(low_cols & (1u << i)))
      pin_hiz(this->pads_[i]);
  }
  for (uint8_t i = 0; i < this->pad_count_; i++) {
    if (i != row && (low_cols & (1u << i)))
      pin_out(this->pads_[i], false);
  }
  pin_out(this->pads_[row], true);
}

void VapeLEDComponent::scan_loop_() {
  for (;;) {
    xSemaphoreTake(this->pin_mutex_, portMAX_DELAY);

    if (!this->raw_mode_.load()) {
      bool driven = false;

      for (uint8_t row = 0; row < this->pad_count_; row++) {
        const uint8_t cols = this->live_[row].load();
        if (!cols)
          continue;

        this->drive_row_(row, cols);
        delayMicroseconds(this->row_us_[row].load());
        driven = true;
      }

      if (driven)
        this->release_all_();
    }

    xSemaphoreGive(this->pin_mutex_);

    // Yield so ESPHome, WiFi, and set_pins() get a turn.
    vTaskDelay(1);
  }
}

// ---------------------------------------------------------------------------
// Staging helpers
// ---------------------------------------------------------------------------

void VapeLEDComponent::publish_() {
  if (this->in_writer_)
    return;
  for (uint8_t i = 0; i < MAX_PADS; i++)
    this->live_[i].store(this->pending_[i]);
}

void VapeLEDComponent::put_(uint8_t anode, uint8_t cathode, bool enabled) {
  if (anode >= MAX_PADS || cathode >= MAX_PADS || anode == cathode)
    return;
  if (enabled)
    this->pending_[anode] |= (1u << cathode);
  else
    this->pending_[anode] &= ~(1u << cathode);
}

const VapeLEDComponent::Symbol *
VapeLEDComponent::find_symbol_(const std::string &name) {
  for (const auto &sym : this->symbols_) {
    if (sym.name == name)
      return &sym;
  }
  if (!this->warned_unknown_symbol_) {
    this->warned_unknown_symbol_ = true;
    ESP_LOGW(TAG, "Unknown symbol '%s' (only warned once)", name.c_str());
  }
  return nullptr;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

void VapeLEDComponent::clear() {
  for (uint8_t i = 0; i < MAX_PADS; i++)
    this->pending_[i] = 0;
  this->publish_();
}

void VapeLEDComponent::set_all(bool enabled) {
  if (!enabled) {
    this->clear();
    return;
  }
  for (const auto &digit : this->digits_) {
    for (const auto &seg : digit)
      this->put_(seg.anode, seg.cathode, true);
  }
  for (const auto &sym : this->symbols_) {
    for (const auto &seg : sym.segments)
      this->put_(seg.anode, seg.cathode, true);
  }
  this->publish_();
}

void VapeLEDComponent::set_segment(uint8_t anode, uint8_t cathode,
                                   bool enabled) {
  if (anode < 1 || cathode < 1)
    return;
  this->put_(anode - 1, cathode - 1, enabled);
  this->publish_();
}

bool VapeLEDComponent::is_segment_on(uint8_t anode, uint8_t cathode) const {
  if (anode < 1 || cathode < 1 || anode > MAX_PADS || cathode > MAX_PADS)
    return false;
  return (this->pending_[anode - 1] & (1u << (cathode - 1))) != 0;
}

uint16_t VapeLEDComponent::segment_count() const {
  uint16_t n = this->digits_.size() * SEGMENTS_PER_DIGIT;
  for (const auto &sym : this->symbols_)
    n += sym.segments.size();
  return n;
}

void VapeLEDComponent::set_segment_index(uint16_t index, bool enabled) {
  const uint16_t digit_segments = this->digits_.size() * SEGMENTS_PER_DIGIT;
  if (index < digit_segments) {
    const Segment &seg =
        this->digits_[index / SEGMENTS_PER_DIGIT][index % SEGMENTS_PER_DIGIT];
    this->put_(seg.anode, seg.cathode, enabled);
    this->publish_();
    return;
  }
  index -= digit_segments;
  for (const auto &sym : this->symbols_) {
    if (index < sym.segments.size()) {
      this->put_(sym.segments[index].anode, sym.segments[index].cathode,
                 enabled);
      this->publish_();
      return;
    }
    index -= sym.segments.size();
  }
}

// ---------------------------------------------------------------------------
// Digits
// ---------------------------------------------------------------------------

void VapeLEDComponent::put_digit_(uint8_t position, uint8_t digit) {
  if (position >= this->digits_.size())
    return;

  uint8_t pattern = 0;
  if (digit == DIGIT_DASH)
    pattern = 0b0000001; // segment G only
  else if (digit <= 9)
    pattern = DIGIT_MAP[digit];

  const auto &segs = this->digits_[position];
  for (uint8_t i = 0; i < SEGMENTS_PER_DIGIT; i++)
    this->put_(segs[i].anode, segs[i].cathode, (pattern & (0x40 >> i)) != 0);
}

void VapeLEDComponent::set_digit(uint8_t position, uint8_t digit) {
  this->put_digit_(position, digit);
  this->publish_();
}

void VapeLEDComponent::set_number(uint8_t left, uint8_t right) {
  // Both digits change in one publish so the display never shows a half-update.
  this->put_digit_(0, left);
  this->put_digit_(1, right);
  this->publish_();
}

void VapeLEDComponent::show_value(int value, bool leading_zero) {
  const int n = this->digits_.size();
  if (n == 0)
    return;

  long max_value = 1;
  for (int i = 0; i < n && i < 9; i++)
    max_value *= 10;
  max_value -= 1;

  if (value < 0)
    value = 0;
  if (value > max_value)
    value = max_value;

  int remaining = value;
  for (int pos = n - 1; pos >= 0; pos--) {
    uint8_t d;
    if (pos == n - 1 || remaining > 0 || leading_zero)
      d = remaining % 10;
    else
      d = DIGIT_BLANK;
    this->put_digit_(pos, d);
    remaining /= 10;
  }
  this->publish_();
}

void VapeLEDComponent::show_value(double value, bool leading_zero) {
  if (!std::isfinite(value)) {
    this->show_dashes();
    return;
  }
  if (value < 0)
    value = 0;
  if (value > 1e9)
    value = 1e9;
  this->show_value(static_cast<int>(std::lround(value)), leading_zero);
}

void VapeLEDComponent::show_dashes() {
  for (uint8_t pos = 0; pos < this->digits_.size(); pos++)
    this->put_digit_(pos, DIGIT_DASH);
  this->publish_();
}

// ---------------------------------------------------------------------------
// Symbols
// ---------------------------------------------------------------------------

void VapeLEDComponent::set_symbol(const std::string &name, bool enabled) {
  const Symbol *sym = this->find_symbol_(name);
  if (sym == nullptr)
    return;
  for (const auto &seg : sym->segments)
    this->put_(seg.anode, seg.cathode, enabled);
  this->publish_();
}

void VapeLEDComponent::set_symbol_level(const std::string &name,
                                        uint8_t level) {
  const Symbol *sym = this->find_symbol_(name);
  if (sym == nullptr)
    return;
  for (size_t i = 0; i < sym->segments.size(); i++)
    this->put_(sym->segments[i].anode, sym->segments[i].cathode, i < level);
  this->publish_();
}

// ---------------------------------------------------------------------------
// Raw pin testing
// ---------------------------------------------------------------------------

void VapeLEDComponent::apply_pins_(const std::string &states) {
  for (uint8_t i = 0; i < this->pad_count_ && i < states.size(); i++) {
    const gpio_num_t gpio = this->pads_[i];
    switch (states[i]) {
    case 'H':
    case 'L':
      pin_out(gpio, states[i] == 'H');
      break;
    case 'U':
      gpio_set_direction(gpio, GPIO_MODE_INPUT);
      gpio_set_pull_mode(gpio, GPIO_PULLUP_ONLY);
      break;
    case 'D':
      gpio_set_direction(gpio, GPIO_MODE_INPUT);
      gpio_set_pull_mode(gpio, GPIO_PULLDOWN_ONLY);
      break;
    default: // 'Z'
      pin_hiz(gpio);
      break;
    }
  }
}

void VapeLEDComponent::set_pins(const std::string &states) {
  xSemaphoreTake(this->pin_mutex_, portMAX_DELAY);
  this->raw_mode_.store(true);
  this->release_all_();
  this->apply_pins_(states);
  xSemaphoreGive(this->pin_mutex_);
  ESP_LOGI(TAG, "Pins (pads 1..%u): %s", this->pad_count_, states.c_str());
}

void VapeLEDComponent::stop_raw() {
  xSemaphoreTake(this->pin_mutex_, portMAX_DELAY);
  this->raw_mode_.store(false);
  this->release_all_();
  xSemaphoreGive(this->pin_mutex_);
}

} // namespace vape_led
} // namespace esphome
