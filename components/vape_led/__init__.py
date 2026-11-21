import esphome.codegen as cg

# Shared class definition. The platform schema lives in display.py:
#
#   display:
#     - platform: vape_led
#       ...
vape_led_ns = cg.esphome_ns.namespace("vape_led")
VapeLEDComponent = vape_led_ns.class_("VapeLEDComponent", cg.PollingComponent)
