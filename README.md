# SkyPulse Console – firmware source

Source for the SkyPulse Console firmware, published under the GNU GPL v3
(see [LICENSE](LICENSE)) because it is built with [ESPHome](https://esphome.io).
Official builds and support: <https://skypulse-console.github.io/>

- `receiver/` – LilyGO T3 V1.6.1 receiver firmware
- `display/` – Guition JC1060P470 7" display firmware

Build with ESPHome 2026.10.2:

```
esphome -s board_mhz 868 compile receiver/receiver.yaml
esphome compile display/display.yaml
```

Modified builds must not be called "SkyPulse Console".

Third-party licences: ESPHome (GPLv3/MIT), LVGL (MIT), ESP-IDF (Apache 2.0),
Davis frequency tables from kobuki/VPTools (CC BY-SA 3.0), Manrope (OFL 1.1),
Roboto and Material Design Icons (Apache 2.0). "Davis", "Vantage Pro2" and
"Vantage Vue" are trademarks of Davis Instruments; this project is not
affiliated with Davis.
