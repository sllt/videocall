# OTA Partition Migration Guide

This project currently uses a single `factory` application partition (~14.5 MB), which does not
support over-the-air (OTA) firmware updates. To enable OTA while preserving your existing NVS data
(e.g. sound/volume settings), follow the steps below.

## 1. Check Current Partition Table

Your current `partitions.csv` looks like:

```
# Name, Type, SubType, Offset, Size
nvs,      data, nvs,     0x9000,   24K
phy_init, data, phy,     0xF000,   4K
factory,  app,  factory, 0x10000, 0x0E80000 (~14.5 MB)
coredump, data, coredump,0x0E90000,0x170000 (~1.5 MB)
```

There is only one app partition (`factory`), so OTA is not possible.

## 2. New OTA-Capable Partition Table

We provide `ota_product/partitions_ota.csv` with the following layout:

```
# Name,   Type, SubType, Offset,   Size
nvs,      data, nvs,     0x9000,    24K
otadata,  data, ota,     0xF000,    8K
phy_init, data, phy,     0x11000,   4K
factory,  app,  factory, 0x12000,   1M
ota_0,    app,  ota_0,   0x112000, 5M
ota_1,    app,  ota_1,   0x612000, 5M
storage,  data, spiffs,  0xB12000, 1M
coredump, data, coredump,0xC12000, 1M
```

This supports OTA and keeps NVS/coredump/storage data.

## 3. Configure `sdkconfig`

Append the following lines to `sdkconfig.defaults` (or merge with existing defaults):

```
CONFIG_PARTITION_TABLE_CUSTOM=y
CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="ota_product/partitions_ota.csv"
CONFIG_PARTITION_TABLE_OFFSET=0x8000
CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y
CONFIG_ESP_HTTPS_OTA=y
```

Re-run `idf.py menuconfig` if necessary. Ensure the custom partition table is selected.

## 4. Perform a Full Flash Erase

Changing partition layout requires erasing the flash:

```bash
idf.py erase-flash
yes
yes
```
(This will wipe existing NVS data. Make sure to back up sound/volume settings or reinitialize them in firmware.)

## 5. Flash Firmware with New Layout

```bash
idf.py -B build_ota build flash
```

Now the device boots from `factory` once and future OTAs can target `ota_0` / `ota_1`.

## 6. OTA Service Implementation

After switching to the OTA partition table, you can implement the upgrade service (e.g. download image via HTTPS and call `esp_https_ota`). Ensure the service publishes status/progress back to `/sys/{productKey}/{deviceId}/thing/service/upgrade/call_reply` or relevant event topics.

