import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import pins
from esphome.const import CONF_ID, CONF_LAMBDA

from . import VapeLEDComponent

DEPENDENCIES = ["esp32"]

CONF_PADS = "pads"
CONF_DIGITS = "digits"
CONF_SYMBOLS = "symbols"
CONF_SLOT_US = "slot_us"
CONF_PAD_SLOT_US = "pad_slot_us"
CONF_AUTO_CLEAR_ENABLED = "auto_clear_enabled"
CONF_SCAN_MODE = "scan_mode"
CONF_FRAME_GAP_US = "frame_gap_us"

MIN_PADS = 2
MAX_PADS = 8
SEGMENT_KEYS = "abcdefg"


def _unique_pads(value):
    if len(set(value)) != len(value):
        raise cv.Invalid("Each pad must use a different GPIO")
    return value


# An [anode, cathode] pair of pad numbers. Pads are numbered from 1.
_PAIR = cv.All(
    cv.ensure_list(cv.int_range(min=1, max=MAX_PADS)),
    cv.Length(min=2, max=2),
)


def _symbol_segments(value):
    """A symbol is one [anode, cathode] pair, or an ordered list of pairs."""
    if not isinstance(value, list) or not value:
        raise cv.Invalid("Expected an [anode, cathode] pair or a list of pairs")
    if all(isinstance(v, int) for v in value):
        value = [value]
    return cv.ensure_list(_PAIR)(value)


_DIGIT = cv.Schema({cv.Required(key): _PAIR for key in SEGMENT_KEYS})

_SLOT_US = cv.int_range(min=50, max=20000)


def _validate_pairs(config):
    pad_count = len(config[CONF_PADS])

    def check(pair, where):
        anode, cathode = pair
        if anode > pad_count or cathode > pad_count:
            raise cv.Invalid(
                f"{where}: pad {max(anode, cathode)} doesn't exist, only {pad_count} pads are configured"
            )
        if anode == cathode:
            raise cv.Invalid(f"{where}: anode and cathode can't be the same pad")

    for d, digit in enumerate(config.get(CONF_DIGITS, [])):
        for key in SEGMENT_KEYS:
            check(digit[key], f"digits[{d}].{key}")

    for name, segments in config.get(CONF_SYMBOLS, {}).items():
        for i, pair in enumerate(segments):
            check(pair, f"symbols.{name}[{i}]")

    if CONF_PAD_SLOT_US in config and len(config[CONF_PAD_SLOT_US]) != pad_count:
        raise cv.Invalid(f"pad_slot_us needs exactly {pad_count} values, one per pad")

    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(VapeLEDComponent),
            # GPIO for each pad, in order (pad 1, 2, ...).
            cv.Required(CONF_PADS): cv.All(
                cv.ensure_list(pins.internal_gpio_output_pin_number),
                cv.Length(min=MIN_PADS, max=MAX_PADS),
                _unique_pads,
            ),
            # Seven-segment digits, leftmost first. Each segment is [anode, cathode].
            cv.Optional(CONF_DIGITS): cv.ensure_list(_DIGIT),
            # Named icons. Each is one [anode, cathode] pair, or an ordered list of pairs.
            cv.Optional(CONF_SYMBOLS): cv.Schema({cv.string_strict: _symbol_segments}),
            # Slot time for every row, in microseconds.
            cv.Optional(CONF_SLOT_US): _SLOT_US,
            # Optional per-pad override (one value per pad). Applied after slot_us.
            cv.Optional(CONF_PAD_SLOT_US): cv.ensure_list(_SLOT_US),
            # "auto" uses the hardware timer on chips that support it and the FreeRTOS
            # task everywhere else. "task" forces the task scan.
            cv.Optional(CONF_SCAN_MODE, default="auto"): cv.one_of(
                "auto", "task", lower=True
            ),
            # Idle time between frames, in microseconds. Only used by the timer scan.
            cv.Optional(CONF_FRAME_GAP_US): cv.int_range(min=0, max=20000),
            cv.Optional(CONF_LAMBDA): cv.lambda_,
            # Defaults to true if a lambda is configured, false otherwise.
            cv.Optional(CONF_AUTO_CLEAR_ENABLED): cv.boolean,
        }
    ).extend(cv.polling_component_schema("1s")),
    _validate_pairs,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    cg.add(var.set_pad_count(len(config[CONF_PADS])))
    for pad, gpio in enumerate(config[CONF_PADS], start=1):
        cg.add(var.set_pad_gpio(pad, gpio))

    for d, digit in enumerate(config.get(CONF_DIGITS, [])):
        for s, key in enumerate(SEGMENT_KEYS):
            anode, cathode = digit[key]
            cg.add(var.set_digit_segment(d, s, anode, cathode))

    for name, segments in config.get(CONF_SYMBOLS, {}).items():
        for anode, cathode in segments:
            cg.add(var.add_symbol_segment(name, anode, cathode))

    if CONF_SLOT_US in config:
        cg.add(var.set_slot_us(config[CONF_SLOT_US]))

    if CONF_PAD_SLOT_US in config:
        for pad, us in enumerate(config[CONF_PAD_SLOT_US], start=1):
            cg.add(var.set_row_us(pad, us))

    cg.add(var.set_force_task(config[CONF_SCAN_MODE] == "task"))

    if CONF_FRAME_GAP_US in config:
        cg.add(var.set_frame_gap_us(config[CONF_FRAME_GAP_US]))

    if CONF_LAMBDA in config:
        writer = await cg.process_lambda(
            config[CONF_LAMBDA],
            [(VapeLEDComponent.operator("ref"), "it")],
            return_type=cg.void,
        )
        cg.add(var.set_writer(writer))

    cg.add(
        var.set_auto_clear(config.get(CONF_AUTO_CLEAR_ENABLED, CONF_LAMBDA in config))
    )
